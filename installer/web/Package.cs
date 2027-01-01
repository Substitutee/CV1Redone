using System;
using System.IO;
using System.Security.Cryptography;
using System.IO.Compression;
class Package {
    static void Main(string[] args) {
        string root = Path.GetFullPath(args[0]);
        int build = System.Diagnostics.FileVersionInfo.GetVersionInfo(Path.Combine(root, "CV1 Redone.exe")).FileBuildPart;
        if (build <= 0) throw new InvalidDataException("Missing CV1 build number. Rebuild the frontend.");
        string dest = Path.Combine(Path.GetFullPath(args[1]), "CV1-Redone-Package.zip");
        string temp = dest+"."+Guid.NewGuid().ToString("N");
        using(var zip=ZipFile.Open(temp,ZipArchiveMode.Create)) {
            foreach(var name in File.ReadAllLines("Files.txt"))
                zip.CreateEntryFromFile(Path.Combine(root,name),name,CompressionLevel.Optimal);
        }
        if(File.Exists(dest)) File.Replace(temp,dest,null); else File.Move(temp,dest);
        using(var sha=SHA256.Create())
        using(var stream=File.OpenRead(dest))
            File.WriteAllText(dest+".sha256",BitConverter.ToString(sha.ComputeHash(stream)).Replace("-","").ToLowerInvariant()+"\n",System.Text.Encoding.ASCII);
        string version = Path.Combine(Path.GetDirectoryName(dest), "version.txt");
        File.WriteAllText(version, build.ToString(System.Globalization.CultureInfo.InvariantCulture)+"\n", System.Text.Encoding.ASCII);
        Console.WriteLine(version);
        Console.WriteLine("Upload all three files together at the root of the packages branch:");
        Console.WriteLine(dest);
        Console.WriteLine(dest+".sha256");
    }
}
