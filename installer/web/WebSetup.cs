using System;
using System.IO;
using FileAttributes = System.IO.FileAttributes;
using System.IO.Compression;
using System.Net;
using System.Linq;
using System.Collections.Generic;
using System.Reflection;
using System.Security.Cryptography;
using System.Web.Script.Serialization;
using WixToolset.Dtf.WindowsInstaller;

public static class WebSetup {
    const string Repo = "Substitutee/CV1Redone";
    const string BranchApi = "https://api.github.com/repositories/1517421953/branches/packages";
    const string Asset = "CV1-Redone-Package.zip";
    const int Limit = 128 * 1024 * 1024;
    public static string[] Files() {
        using (var r = new StreamReader(Assembly.GetExecutingAssembly().GetManifestResourceStream("Files.txt")))
            return r.ReadToEnd().Split(new char[]{'\r','\n'},StringSplitOptions.RemoveEmptyEntries);
    }
    static byte[] Read(Stream input,int limit) {
        using (var output = new MemoryStream()) {
            var buf = new byte[65536];
            int n;
            while((n=input.Read(buf,0,buf.Length))!=0) {
                if(output.Length+n>limit) throw new InvalidDataException("Download exceeds its size limit.");
                output.Write(buf,0,n);
            }
            return output.ToArray();
        }
    }
    static byte[] Get(string url,int limit) {
        for(int hop=0;hop<5;hop++) {
            var uri = new Uri(url);
            if (uri.Scheme!="https" || !uri.IsDefaultPort || uri.UserInfo!="" ||
                (uri.Host!="api.github.com" && uri.Host!="raw.githubusercontent.com"))
                throw new InvalidDataException("Unexpected GitHub download address.");
            var req=(HttpWebRequest)WebRequest.Create(uri);
            req.UserAgent="CV1Redone-WebSetup/1.0";
            req.AllowAutoRedirect=false;
            req.Timeout=30000; req.ReadWriteTimeout=30000;
            req.CachePolicy = new System.Net.Cache.RequestCachePolicy(System.Net.Cache.RequestCacheLevel.NoCacheNoStore);
            using(var res=(HttpWebResponse)req.GetResponse()) {
                if((int)res.StatusCode>=300 && (int)res.StatusCode<400) {
                    url=new Uri(uri,res.Headers["Location"]).AbsoluteUri; continue;
                }
                if(res.StatusCode!=HttpStatusCode.OK) throw new InvalidDataException("Unexpected download status.");
                using(var stream=res.GetResponseStream()) return Read(stream,limit);
            }
        }
        throw new InvalidDataException("Too many download redirects.");
    }
    public static Dictionary<string,byte[]> Fetch(Func<string,int,byte[]> get) {
        // Resolve one snapshot. Never fetch the digest and payload from a moving branch tip.
        var json = System.Text.Encoding.UTF8.GetString(get(BranchApi,2000000));
        var branch = new JavaScriptSerializer().Deserialize<Dictionary<string,object>>(json);
        var commit = (Dictionary<string,object>)branch["commit"];
        var revision = (string)commit["sha"];
        if ((string)branch["name"]!="packages" || revision.Length!=40 || !revision.All(Uri.IsHexDigit) ||
            !String.Equals((string)commit["url"], "https://api.github.com/repos/"+Repo+"/commits/"+revision,
                StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("Unexpected package repository or revision.");
        string url = "https://raw.githubusercontent.com/"+Repo+"/"+revision+"/"+Asset;
        string digest = System.Text.Encoding.ASCII.GetString(get(url+".sha256",128)).Trim();
        if(digest.Length!=64 || !digest.All(Uri.IsHexDigit)) throw new InvalidDataException("Invalid package checksum file.");
        var bytes=get(url,Limit);
        using(var sha=SHA256.Create()) {
            string hash=BitConverter.ToString(sha.ComputeHash(bytes)).Replace("-","");
            if(!hash.Equals(digest,StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("The package failed SHA-256 verification.");
        }
        return Unpack(bytes);
    }
    public static Dictionary<string,byte[]> Unpack(byte[] bytes) {
        var required=Files();
        var data=new Dictionary<string,byte[]>(StringComparer.Ordinal);
        int left=Limit;
        using(var zip=new ZipArchive(new MemoryStream(bytes),ZipArchiveMode.Read)) {
            foreach(var e in zip.Entries) {
                if(!required.Contains(e.FullName) || e.Length<1 || e.Length>left) throw new InvalidDataException("Unexpected package contents.");
                using(var stream=e.Open()) {
                    var content=Read(stream,(int)e.Length);
                    if(content.Length!=e.Length)throw new InvalidDataException("Incomplete file.");
                    data.Add(e.FullName,content);
                    left-=content.Length;
                }
            }
        }
        if(data.Count!=required.Length) throw new InvalidDataException("Incomplete CV1 Redone package.");
        return data;
    }
    // Only known program files participate. Data and all other files are left alone.
    static string Target(string root,string name) {
        var path=Path.GetFullPath(Path.Combine(root,name));
        for(var dir=new DirectoryInfo(Path.GetDirectoryName(path));dir!=null;dir=dir.Parent)
            if(dir.Exists && (dir.Attributes&FileAttributes.ReparsePoint)!=0)
                throw new IOException("Select a folder without directory links.");
        if(File.Exists(path) && (File.GetAttributes(path)&FileAttributes.ReparsePoint)!=0)
            throw new IOException("A program file is a link.");
        return path;
    }
    public static void Apply(string root,string suffix,Dictionary<string,byte[]> data) {
        foreach(string name in Files()) {
            string file=Target(root,name), tmp=file+suffix;
            Directory.CreateDirectory(Path.GetDirectoryName(file));
            byte[] body=data[name];
            using(var f=new FileStream(tmp,FileMode.CreateNew,FileAccess.Write,FileShare.None)) f.Write(body,0,body.Length);
            if(File.Exists(file)) File.Replace(tmp,file,tmp+".bak");
            else {
                using(File.Open(tmp+".new",FileMode.CreateNew)) {}
                File.Move(tmp,file);
            }
        }
    }
    public static void Finish(string root,string suffix,bool undo) {
        foreach(string name in Files().Reverse()) {
            string file=Target(root,name), tmp=file+suffix;
            if(File.Exists(tmp+".bak")) {
                if(undo) {
                    if(File.Exists(file)) File.Replace(tmp+".bak",file,null);
                    else File.Move(tmp+".bak",file);
                } else File.Delete(tmp+".bak");
            }
            if(File.Exists(tmp+".new")) {
                if(undo && !File.Exists(tmp)) File.Delete(file);
                File.Delete(tmp+".new");
            }
            if(File.Exists(tmp))File.Delete(tmp);
        }
    }
    [CustomAction]
    public static ActionResult Prepare(Session s) {
        var data=new CustomActionData();
        data.Add("root",s["INSTALLFOLDER"]); data.Add("suffix",".cv1-"+Guid.NewGuid().ToString("N"));
        foreach(string action in new[]{"FetchPackage","UndoPackage","CommitPackage"}) s[action]=data.ToString();
        return ActionResult.Success;
    }
    [CustomAction]
    public static ActionResult FetchPackage(Session s) {
        try {
            ServicePointManager.SecurityProtocol=SecurityProtocolType.Tls12;
            s.Log("CV1 Redone: retrieving the packages branch.");
            var payload=Fetch(Get);
            s.Log("CV1 Redone: checksum and contents verified, applying files.");
            Apply(s.CustomActionData["root"],s.CustomActionData["suffix"],payload);
            return ActionResult.Success;
        } catch(Exception ex) {
            s.Log("CV1 Redone download failed: "+ex);
            string msg=ex is WebException ? "Check your internet connection and the ZIP and checksum on the packages branch of Substitutee/CV1Redone." :
                ex is InvalidDataException ? ex.Message : "Close CV1 Redone and SteamVR, then check the installation folder.";
            using(var r=new Record(0)) {
                r.FormatString="CV1 Redone could not install the latest package. "+msg;
                s.Message(InstallMessage.Error,r);
            }
            return ActionResult.Failure;
        }
    }
    [CustomAction] public static ActionResult UndoPackage(Session s) {
        Finish(s.CustomActionData["root"],s.CustomActionData["suffix"],true);return ActionResult.Success;
    }
    [CustomAction] public static ActionResult CommitPackage(Session s) {
        Finish(s.CustomActionData["root"],s.CustomActionData["suffix"],false);return ActionResult.Success;
    }
}
