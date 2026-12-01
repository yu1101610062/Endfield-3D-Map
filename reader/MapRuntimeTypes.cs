using System.Buffers.Binary;
using System.Diagnostics;
using System.Text;

// Small compatibility types for the EndfieldStudio VFS reader. The release
// target compiles only this game's archive reader and the two required codecs.
namespace AnimeStudio;

enum FileType { Unknown, VFSFile }
public enum GameType { ArknightsEndfield, ArknightsEndfieldCB3 }

public sealed class FileReader : EndianBinaryReader {
    internal FileType FileType { get; }
    public FileReader(string name, Stream stream, bool leaveOpen) : base(stream, leaveOpen) {
        if (stream.Length >= 8 && VFSUtils.IsValidHeader(this, GameType.ArknightsEndfield))
            FileType = FileType.VFSFile;
    }
}

public class EndianBinaryReader : BinaryReader {
    public EndianType Endian { get; set; } = EndianType.BigEndian;
    public long Position { get => BaseStream.Position; set => BaseStream.Position = value; }
    public long Remaining => BaseStream.Length - Position;

    public EndianBinaryReader(Stream stream, bool leaveOpen = false)
        : base(stream, Encoding.UTF8, leaveOpen) { }

    public override ushort ReadUInt16() {
        ushort value = base.ReadUInt16();
        return Endian == EndianType.BigEndian ? BinaryPrimitives.ReverseEndianness(value) : value;
    }

    public override uint ReadUInt32() {
        uint value = base.ReadUInt32();
        return Endian == EndianType.BigEndian ? BinaryPrimitives.ReverseEndianness(value) : value;
    }
}

[Flags]
public enum ArchiveFlags { BlocksInfoAtTheEnd = 0x80, BlockInfoNeedPaddingAtStart = 0x200 }
public enum StorageBlockFlags : ushort { }

public static class BundleFile {
    public sealed class Header {
        public string signature, unityVersion, unityRevision;
        public uint version, compressedBlocksInfoSize, uncompressedBlocksInfoSize, encFlags;
        public long size;
        public ArchiveFlags flags;
    }
    public sealed class StorageBlock {
        public uint compressedSize, uncompressedSize, extra;
        public StorageBlockFlags flags;
    }
    public sealed class Node {
        public long offset, size;
        public uint flags;
        public string path;
    }
}

internal static class Logger {
    [Conditional("TRACE_VFS")]
    public static void Verbose(string message) => Console.Error.WriteLine(message);
    public static void Warning(string message) => Console.Error.WriteLine(message);
}

// The upstream file also contains code for an older beta format. This
// build accepts only the release format and has no beta parameters.
internal static partial class CryptoHelper {
    internal static byte[] VFSCB3AESIV => throw new NotSupportedException();
    internal static byte[] VFSCB3AESKey => throw new NotSupportedException();
    internal static byte[] VFSCB3AESSBox => throw new NotSupportedException();
}
