using AnimeStudio;
using System.Reflection;
using System.Text.Json;

if (args is ["--stdio"]) {
    try {
        ReadVfsFromStandardInput();
    } catch (Exception e) {
        Console.Error.WriteLine($"{e.GetType().Name}: {e.Message}");
        Environment.ExitCode = 1;
    }
    return;
}

Console.Error.WriteLine("Usage: Reader --stdio");
Environment.ExitCode = 2;

static void ReadVfsFromStandardInput() {
    var blocksField = typeof(VFSFile).GetField("m_BlocksInfo", BindingFlags.Instance | BindingFlags.NonPublic)
        ?? throw new MissingFieldException(nameof(VFSFile), "m_BlocksInfo");
    string line;
    using var output = Console.OpenStandardOutput();
    while ((line = Console.ReadLine()) != null) {
        using var input = new MemoryStream(Convert.FromBase64String(line), writable: false);
        using var reader = new FileReader("chunk.ab", input, false);
        if (reader.FileType != FileType.VFSFile) throw new InvalidDataException("Expected a VFS bundle");
        var archive = new VFSFile(reader, "chunk.ab", GameType.ArknightsEndfield, 128L * 1024 * 1024);
        try {
            var blocks = (List<BundleFile.StorageBlock>)blocksField.GetValue(archive);
            if (blocks.Any(block => ((int)block.flags & 0x80) != 0))
                throw new InvalidDataException("Unreadable protected navigation block");
            using var record = new MemoryStream();
            using var json = new Utf8JsonWriter(record);
            json.WriteStartObject();
            foreach (var entry in archive.fileList) {
                using var buffer = new MemoryStream();
                entry.stream.Position = 0;
                entry.stream.CopyTo(buffer);
                json.WriteBase64String(entry.fileName, buffer.GetBuffer().AsSpan(0, checked((int)buffer.Length)));
            }
            json.WriteEndObject();
            json.Flush();
            record.Position = 0;
            record.CopyTo(output);
            output.WriteByte((byte)'\n');
            output.Flush();
        } finally {
            foreach (var entry in archive.fileList) entry.stream.Dispose();
        }
    }
}
