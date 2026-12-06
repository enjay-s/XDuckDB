import io.airlift.slice.Slices;
import io.trino.FeaturesConfig;
import io.trino.execution.buffer.CompressionCodec;
import io.trino.execution.buffer.PagesSerdes;
import io.trino.metadata.InternalBlockEncodingSerde;
import io.trino.operator.InterpretedHashGenerator;
import io.trino.operator.NullSafeHashCompiler;
import io.trino.operator.aggregation.DecimalAverageAggregation;
import io.trino.operator.aggregation.DecimalSumAggregation;
import io.trino.operator.aggregation.state.LongDecimalWithOverflowAndLongStateFactory;
import io.trino.operator.aggregation.state.LongDecimalWithOverflowAndLongStateSerializer;
import io.trino.operator.aggregation.state.LongDecimalWithOverflowStateFactory;
import io.trino.operator.aggregation.state.LongDecimalWithOverflowStateSerializer;
import io.trino.server.PagesInputStreamFactory;
import io.trino.spi.Page;
import io.trino.spi.block.BitArrayBlock;
import io.trino.spi.block.Int128ArrayBlockBuilder;
import io.trino.spi.block.IntArrayBlock;
import io.trino.spi.block.LongArrayBlock;
import io.trino.spi.block.VariableWidthBlock;
import io.trino.spi.block.VariableWidthBlockBuilder;
import io.trino.spi.type.BigintType;
import io.trino.spi.type.DateType;
import io.trino.spi.type.DecimalType;
import io.trino.spi.type.Int128;
import io.trino.spi.type.TypeOperators;
import io.trino.spi.type.VarcharType;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;

final class Trino484PageOracle {
    public static void main(String[] args) throws Exception {
        if (args.length != 2) {
            throw new IllegalArgumentException("Usage: Trino484PageOracle <write|verify> <page>");
        }
        var serde = PagesSerdes.createSpillingPagesSerdeFactory(
                InternalBlockEncodingSerde.TESTING_BLOCK_ENCODING_SERDE, CompressionCodec.NONE);
        var source = new LongArrayBlock(4, Optional.of(new long[] {13}), new long[] {0, 0, -1, Long.MIN_VALUE});
        var other = new LongArrayBlock(4, Optional.of(new long[] {10}), new long[] {0, Long.MAX_VALUE, 0, 42});
        var textBuilder = new VariableWidthBlockBuilder(null, 4, 32);
        textBuilder.writeEntry(Slices.utf8Slice("上海"));
        textBuilder.appendNull();
        textBuilder.writeEntry(Slices.utf8Slice(""));
        textBuilder.writeEntry(Slices.utf8Slice("café 🌏"));
        var varchar = textBuilder.buildValueBlock();
        // 日期和 INTEGER 共用 INT_ARRAY。两个 DECIMAL 精度分别用 LONG_ARRAY 和 INT128_ARRAY。
        var dates = new IntArrayBlock(4, Optional.of(new long[] {13}), new int[] {-1, 0, 0, 10957});
        var shortDecimal = new LongArrayBlock(4, Optional.of(new long[] {13}), new long[] {-1234, 0, 0, 999999999999L});
        var decimalBuilder = new Int128ArrayBlockBuilder(null, 4);
        decimalBuilder.writeInt128(-1, -123456789L);
        decimalBuilder.appendNull();
        decimalBuilder.writeInt128(0, 0);
        decimalBuilder.writeInt128(5, 123456789L);
        var longDecimal = decimalBuilder.buildValueBlock();
        var flags = new BitArrayBlock(65, Optional.of(new long[] {-3L, 1}), new long[] {5, 1});
        var states = new LongDecimalWithOverflowStateFactory();
        var stateSerializer = new LongDecimalWithOverflowStateSerializer();
        var stateBuilder = new VariableWidthBlockBuilder(null, 6, 24);
        var merged = states.createSingleState();
        for (long amount : new long[] {17, -25, 70}) {
            var partial = states.createSingleState();
            DecimalSumAggregation.inputShortDecimal(partial, amount);
            stateSerializer.serialize(partial, stateBuilder);
            DecimalSumAggregation.combine(merged, partial);
        }
        stateSerializer.serialize(states.createSingleState(), stateBuilder);
        // 两个 PARTIAL 各自产生进位，FINAL 合并后抵消并保留前面的窄 DECIMAL。
        for (String value : List.of("90000000000000000000000000000000000000", "-90000000000000000000000000000000000000")) {
            var amount = Int128.valueOf(value);
            var inputBuilder = new Int128ArrayBlockBuilder(null, 1);
            inputBuilder.writeInt128(amount.getHigh(), amount.getLow());
            var input = inputBuilder.buildValueBlock();
            var partial = states.createSingleState();
            DecimalSumAggregation.inputLongDecimal(partial, input, 0);
            DecimalSumAggregation.inputLongDecimal(partial, input, 0);
            if (partial.getOverflow() != (amount.isNegative() ? -1 : 1)) {
                throw new AssertionError("Expected a nonzero DECIMAL SUM carry");
            }
            stateSerializer.serialize(partial, stateBuilder);
            DecimalSumAggregation.combine(merged, partial);
        }
        var finalBuilder = new Int128ArrayBlockBuilder(null, 1);
        DecimalSumAggregation.outputDecimal(merged, finalBuilder);
        var path = Path.of(args[1]);
        switch (args[0]) {
            case "write" -> {
                var serializer = serde.createSerializer(Optional.empty());
                var encoded = serializer.serialize(new Page(source));
                Files.write(path, encoded.getBytes());
                new PagesInputStreamFactory(new FeaturesConfig())
                        .write(Files.newOutputStream(Path.of(args[1] + ".response")), List.of(encoded, encoded));
                var columns = serializer.serialize(new Page(source, other));
                Files.write(Path.of(args[1] + ".columns"), columns.getBytes());
                new PagesInputStreamFactory(new FeaturesConfig())
                        .write(Files.newOutputStream(Path.of(args[1] + ".columns.response")), List.of(columns));
                var mixed = serializer.serialize(new Page(varchar, source));
                Files.write(Path.of(args[1] + ".varchar"), mixed.getBytes());
                var typed = serializer.serialize(new Page(dates, shortDecimal, longDecimal));
                Files.write(Path.of(args[1] + ".typed"), typed.getBytes());
                Files.write(Path.of(args[1] + ".boolean"), serializer.serialize(new Page(flags)).getBytes());
                Files.write(Path.of(args[1] + ".decimal-states"),
                        serializer.serialize(new Page(stateBuilder.buildValueBlock())).getBytes());
                Files.write(Path.of(args[1] + ".decimal-final"),
                        serializer.serialize(new Page(finalBuilder.buildValueBlock())).getBytes());
                var avgType = DecimalType.createDecimalType(12, 2);
                var averages = new LongDecimalWithOverflowAndLongStateFactory();
                var avgSerializer = new LongDecimalWithOverflowAndLongStateSerializer();
                var avgStates = new VariableWidthBlockBuilder(null, 4, 64);
                var avgCombined = averages.createSingleState();
                for (long[] batch : new long[][] {{4}, {-11, -6}, {}}) {
                    var partial = averages.createSingleState();
                    for (long value : batch) {
                        DecimalAverageAggregation.inputShortDecimal(partial, value);
                    }
                    avgSerializer.serialize(partial, avgStates);
                    DecimalAverageAggregation.combine(avgCombined, partial);
                }
                var avgOutput = avgType.createBlockBuilder(null, 1);
                DecimalAverageAggregation.outputDecimal(avgType, avgCombined, avgOutput);
                Files.write(Path.of(args[1] + ".average-states"),
                        serializer.serialize(new Page(avgStates.buildValueBlock())).getBytes());
                Files.write(Path.of(args[1] + ".average-final"),
                        serializer.serialize(new Page(avgOutput.build())).getBytes());
                var hash = InterpretedHashGenerator.createPagePrefixHashGenerator(
                        List.of(BigintType.BIGINT), new NullSafeHashCompiler(new TypeOperators()));
                long[] values = {0, 0, -1, Long.MIN_VALUE, Long.MAX_VALUE, 1, -5, 5, 8, 123456789012345L};
                var keys = new Page(new LongArrayBlock(values.length, Optional.of(new long[] {1021}), values));
                var partitions = new ArrayList<String>();
                for (int buckets : new int[] {2, 3, 8, 127}) {
                    for (int position = 0; position < values.length; position++) {
                        int bucket = hash.getPartition(buckets, position, keys);
                        partitions.add(Integer.toString(buckets * 7 - bucket * 7));
                    }
                }
                Files.write(Path.of(args[1] + ".partitions"), partitions);
                var mixedKeys = new Page(varchar, dates, shortDecimal, longDecimal);
                var compositePartitions = new ArrayList<String>();
                var compositeHash = InterpretedHashGenerator.createPagePrefixHashGenerator(
                        List.of(VarcharType.VARCHAR, DateType.DATE, DecimalType.createDecimalType(12, 2),
                                DecimalType.createDecimalType(38, 6)),
                        new NullSafeHashCompiler(new TypeOperators()));
                for (int buckets : new int[] {2, 3, 8, 127}) {
                    for (int position = 0; position < mixedKeys.getPositionCount(); position++) {
                        int bucket = compositeHash.getPartition(buckets, position, mixedKeys);
                        compositePartitions.add(Integer.toString((buckets - bucket) * 7));
                    }
                }
                Files.write(Path.of(args[1] + ".composite-partitions"), compositePartitions);
            }
            case "verify" -> {
                var bits = serde.createDeserializer(Optional.empty()).deserialize(
                        Slices.wrappedBuffer(Files.readAllBytes(Path.of(args[1] + ".boolean"))));
                if (!(bits.getBlock(0) instanceof BitArrayBlock actualFlags) || bits.getPositionCount() != 65) {
                    throw new AssertionError("Expected BIT_ARRAY across the word boundary");
                }
                for (int row = 0; row < 65; row++) {
                    if (flags.isNull(row) != actualFlags.isNull(row) ||
                            (!flags.isNull(row) && flags.getBoolean(row) != actualFlags.getBoolean(row))) {
                        throw new AssertionError("Different BOOLEAN at position " + row);
                    }
                }
                var page = serde.createDeserializer(Optional.empty()).deserialize(Slices.wrappedBuffer(Files.readAllBytes(path)));
                if (page.getPositionCount() != 4 || page.getChannelCount() != 1 ||
                        !(page.getBlock(0) instanceof LongArrayBlock result)) {
                    throw new AssertionError("Expected one LONG_ARRAY block with four positions");
                }
                for (int i = 0; i < 4; i++) {
                    if (source.isNull(i) != result.isNull(i) || (!source.isNull(i) && source.getLong(i) != result.getLong(i))) {
                        throw new AssertionError("Different value at position " + i);
                    }
                }
                var columns = serde.createDeserializer(Optional.empty()).deserialize(
                        Slices.wrappedBuffer(Files.readAllBytes(Path.of(args[1] + ".columns"))));
                if (columns.getPositionCount() != 4 || columns.getChannelCount() != 2) {
                    throw new AssertionError("Expected four positions and two BIGINT columns");
                }
                var expected = List.of(source, other);
                for (int channel = 0; channel < 2; channel++) {
                    if (!(columns.getBlock(channel) instanceof LongArrayBlock actual)) {
                        throw new AssertionError("Expected LONG_ARRAY in channel " + channel);
                    }
                    var wanted = expected.get(channel);
                    for (int row = 0; row < 4; row++) {
                        if (actual.isNull(row) != wanted.isNull(row) ||
                                (!actual.isNull(row) && actual.getLong(row) != wanted.getLong(row))) {
                            throw new AssertionError("Different value at channel " + channel + ", position " + row);
                        }
                    }
                }
                var mixed = serde.createDeserializer(Optional.empty()).deserialize(
                        Slices.wrappedBuffer(Files.readAllBytes(Path.of(args[1] + ".varchar"))));
                if (mixed.getPositionCount() != 4 || mixed.getChannelCount() != 2 ||
                        !(mixed.getBlock(0) instanceof VariableWidthBlock actual)) {
                    throw new AssertionError("Expected a VARCHAR and BIGINT page");
                }
                for (int i = 0; i < 4; i++) {
                    if (actual.isNull(i) != varchar.isNull(i) ||
                            (!actual.isNull(i) && !actual.getSlice(i).equals(varchar.getSlice(i)))) {
                        throw new AssertionError("Different VARCHAR value at position " + i);
                    }
                }
            }
            default -> throw new IllegalArgumentException("Unknown oracle operation");
        }
    }
}
