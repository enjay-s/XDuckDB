import io.airlift.slice.Slices;
import io.trino.FeaturesConfig;
import io.trino.execution.buffer.CompressionCodec;
import io.trino.execution.buffer.PagesSerdes;
import io.trino.metadata.InternalBlockEncodingSerde;
import io.trino.operator.InterpretedHashGenerator;
import io.trino.operator.NullSafeHashCompiler;
import io.trino.server.PagesInputStreamFactory;
import io.trino.spi.Page;
import io.trino.spi.block.LongArrayBlock;
import io.trino.spi.block.VariableWidthBlock;
import io.trino.spi.block.VariableWidthBlockBuilder;
import io.trino.spi.type.BigintType;
import io.trino.spi.type.TypeOperators;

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
            }
            case "verify" -> {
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
