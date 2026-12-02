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
        var path = Path.of(args[1]);
        switch (args[0]) {
            case "write" -> {
                var serializer = serde.createSerializer(Optional.empty());
                var encoded = serializer.serialize(new Page(source));
                Files.write(path, encoded.getBytes());
                new PagesInputStreamFactory(new FeaturesConfig())
                        .write(Files.newOutputStream(Path.of(args[1] + ".response")), List.of(encoded, encoded));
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
            }
            default -> throw new IllegalArgumentException("Unknown oracle operation");
        }
    }
}
