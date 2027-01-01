using System;
using System.IO;
using System.Security.Cryptography;
using System.IO.Compression;
class Package {
    static void Main(string[] args) {
        string root = Path.GetFullPath(args[0]);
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
        Console.WriteLine("Upload both files together at the root of the packages branch:");
        Console.WriteLine(dest);
        Console.WriteLine(dest+".sha256");
    }
}
