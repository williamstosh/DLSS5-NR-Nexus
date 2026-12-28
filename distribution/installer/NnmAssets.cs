using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net.Http;
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

namespace NexusSetup
{
    internal sealed class NnmAsset
    {
        internal string Name, Version, Url, Sha256;
        internal long Bytes;
        internal NnmAsset(string name,string version,string url,string sha,long bytes)
        { Name=name; Version=version; Url=url; Sha256=sha; Bytes=bytes; }
    }

    internal sealed class NnmRelease
    {
        internal string Version;
        internal NnmAsset Full, Core, Manifest, Bridge;
        internal string Identity { get { return Manifest.Sha256.Substring(0,16).ToLowerInvariant(); } }
    }

    // Official release assets and private runtime, with immutable per-digest cache.
    // The fixed published v2.3.0 receipt permits verified offline operation without GitHub.
    internal sealed class NnmAssets
    {
        internal static readonly NnmAsset Runtime = new NnmAsset("PowerShell-7.6.11-win-x64.zip","7.6.11",
            "https://github.com/PowerShell/PowerShell/releases/download/v7.6.11/PowerShell-7.6.11-win-x64.zip",
            "6be9b24d7675e053209e4c7a388f01524d95c8eb083523b45ee40523d91a463a",109631526);
        internal static readonly NnmAsset Official = new NnmAsset("ReShade_Setup_6.9.1_Addon.exe",OfficialSetup.Version,
            OfficialSetup.DownloadUrl,OfficialSetup.ExpectedSha256,4426008);
        private static readonly HttpClient Web = new HttpClient(new HttpClientHandler { AllowAutoRedirect=true });
        private readonly string root, offline; private readonly bool localTest;
        private readonly Dictionary<string,string> verified = new Dictionary<string,string>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string,NnmRelease> releases = new Dictionary<string,NnmRelease>(StringComparer.OrdinalIgnoreCase);
        internal string Root { get { return root; } }
        static NnmAssets() { ServicePointManager.SecurityProtocol=SecurityProtocolType.Tls12; Web.Timeout=TimeSpan.FromMinutes(10); Web.DefaultRequestHeaders.UserAgent.ParseAdd("NR-Nexus-Manager/1"); }
        internal NnmAssets(string cache,string offlineAssets,bool localTest=false)
        { root=Path.GetFullPath(cache); offline=String.IsNullOrWhiteSpace(offlineAssets)?null:Path.GetFullPath(offlineAssets); this.localTest=localTest; }
        internal static JavaScriptSerializer Json() { return new JavaScriptSerializer { MaxJsonLength=8*1024*1024, RecursionLimit=100 }; }
        internal static string Hash(Stream stream)
        { using(var sha=SHA256.Create())return BitConverter.ToString(sha.ComputeHash(stream)).Replace("-",""); }
        internal static string Hash(string file)
        { using(var s=File.OpenRead(file))return Hash(s); }
        internal static string HashText(string text)
        { using(var s=new MemoryStream(Encoding.UTF8.GetBytes(text)))return Hash(s); }
        private static bool Same(string a,string b) { return String.Equals(a,b,StringComparison.OrdinalIgnoreCase); }
        private static bool Digest(string s) { return s!=null && s.Length==64 && s.All(Uri.IsHexDigit); }
        internal static string Inside(string baseDir,string relative)
        {
            if(String.IsNullOrEmpty(relative)||relative.Contains("\\")||relative.Contains(":")||
                relative.Split('/').Any(p=>String.IsNullOrWhiteSpace(p)||p=="."||p==".."||p.EndsWith(".")||p.EndsWith(" ")))
                throw new InvalidDataException("Unexpected package path: "+relative);
            string full=Path.GetFullPath(Path.Combine(baseDir,relative.Replace('/',Path.DirectorySeparatorChar)));
            if(!full.StartsWith(Path.GetFullPath(baseDir).TrimEnd('\\')+"\\",StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("Package path escaped its destination.");
            for(string probe=full; !String.IsNullOrEmpty(probe); probe=Path.GetDirectoryName(probe)){
                if((Directory.Exists(probe)||File.Exists(probe)) && (File.GetAttributes(probe)&FileAttributes.ReparsePoint)!=0)
                    throw new InvalidDataException("Reparse point in package cache: "+probe);
                if(Same(probe,baseDir))break;
            }
            return full;
        }
        private static NnmRelease Published230()
        {
            const string v="2.3.0", prefix="https://github.com/williamstosh/DLSS5-NR-Nexus/releases/download/v2.3.0/";
            Func<string,string,long,NnmAsset> a=(n,h,b)=>new NnmAsset(n,v,prefix+n,h,b);
            return new NnmRelease { Version=v,
                Full=a("NR-Nexus-v2.3.0-03cce01a-windows-x64.zip","f634729d30976e17f862a3ef1a1ca2e88bd7b46c6dd728e1009579f8c0841efe",512754018),
                Core=a("RHI-Nexus-v2.3.0-core.zip","a2deb6c0c7950fb3d339384190832b06be56a07b2b20542787cd05c1bc6d548c",31297736),
                Manifest=a("RHI-Nexus-v2.3.0-manifest.json","affee74a5730e94efa9293bbd662c7304349a158c5c3f60d595183913caa9d05",33528),
                Bridge=a("Bridge-Nexus-v2.3.0-03cce01a.zip","7fcdcc35dc7185bbb2854f68fcd9fb9fc5d0453775ba140404b0e6a79f141a2f",5913994) };
        }
        internal NnmRelease Release(string version,CancellationToken cancellation)
        {
            string requested=String.IsNullOrWhiteSpace(version)?"latest":version.TrimStart('v');
            if(localTest&&offline!=null&&File.Exists(Inside(offline,"nnm-local-release.json"))){
                var local=ReadJson(Inside(offline,"nnm-local-release.json"));string v=local.Str("version");
                if(requested=="latest"||requested==v){
                    if(!System.Text.RegularExpressions.Regex.IsMatch(v,@"^\d+\.\d+\.\d+(?:-[A-Za-z0-9.-]+)?$"))throw new InvalidDataException("Invalid local fixture version.");
                    Func<string,NnmAsset> read=key=>{
                        var row=local.Obj(key);string name=row.Str("name"),sha=row.Str("sha256");long bytes=Convert.ToInt64(row.Str("bytes"));
                        if(name!=Path.GetFileName(name)||!Digest(sha)||bytes<=0)throw new InvalidDataException("Invalid fixture asset "+key);
                        return new NnmAsset(name,v,"",sha,bytes);
                    };
                    return new NnmRelease{Version=v,Full=read("full"),Core=read("core"),Manifest=read("manifest"),Bridge=read("bridge")};
                }
            }
            if(requested=="2.3.0")return Published230();
            NnmRelease result;
            if(releases.TryGetValue(requested,out result))return result;
            if(requested!="latest" && !System.Text.RegularExpressions.Regex.IsMatch(requested,@"^\d+\.\d+\.\d+(?:-[A-Za-z0-9.-]+)?$"))
                throw new ArgumentException("Invalid release version.");
            cancellation.ThrowIfCancellationRequested();
            if(offline!=null){
                result=CachedRelease(requested);
                if(result==null&&requested!="latest")throw new FileNotFoundException("Missing verified release metadata for offline version: "+requested);
                return Remember(requested,result??Published230());
            }
            try {
                string endpoint="https://api.github.com/repos/williamstosh/DLSS5-NR-Nexus/releases/"+
                    (requested=="latest"?"latest":"tags/v"+Uri.EscapeDataString(requested));
                using(var timeout=CancellationTokenSource.CreateLinkedTokenSource(cancellation)){
                    timeout.CancelAfter(TimeSpan.FromSeconds(8));
                    using(var response=Web.GetAsync(endpoint,timeout.Token).GetAwaiter().GetResult()){
                        response.EnsureSuccessStatusCode();
                        var data=Json().DeserializeObject(response.Content.ReadAsStringAsync().GetAwaiter().GetResult()) as IDictionary<string,object>;
                        result=CachePublishedRelease(data,requested);
                    }
                }
            } catch {
                cancellation.ThrowIfCancellationRequested();
                result=CachedRelease(requested);
                if(result==null&&requested!="latest")throw;
                result=result??Published230();
            }
            return Remember(requested,result);
        }
        private NnmRelease Remember(string requested,NnmRelease release)
        {
            releases[requested]=release;releases[release.Version]=release;return release;
        }
        private static bool StableVersion(string version)
        {
            Version parsed;
            return version!=null&&System.Text.RegularExpressions.Regex.IsMatch(version,@"^\d+\.\d+\.\d+$")&&Version.TryParse(version,out parsed);
        }
        private static NnmRelease ParsePublishedRelease(IDictionary<string,object> data,string requested)
        {
            if(data==null)throw new InvalidDataException("Invalid official Release metadata.");
            string actual=data.Str("tag_name").TrimStart('v');
            if(data.Flag("draft")||data.Flag("prerelease")||!StableVersion(actual)||(requested!="latest"&&requested!=actual))
                throw new InvalidDataException("Unexpected published release identity.");
            if(actual=="2.3.0")return Published230();
            // Reuse the official asset selection contract for both online and cached metadata.
            var rows=data.Rows("assets").ToList();
            return new NnmRelease{Version=actual,
                Manifest=SelectAsset(rows,actual,n=>n=="RHI-Nexus-v"+actual+"-manifest.json"),
                Core=SelectAsset(rows,actual,n=>n=="RHI-Nexus-v"+actual+"-core.zip"),
                Full=SelectAsset(rows,actual,n=>n.StartsWith("NR-Nexus-v"+actual+"-",StringComparison.Ordinal)&&n.EndsWith("-windows-x64.zip",StringComparison.Ordinal)),
                Bridge=SelectAsset(rows,actual,n=>n.StartsWith("Bridge-Nexus-v"+actual+"-",StringComparison.Ordinal)&&n.EndsWith(".zip",StringComparison.Ordinal),false)};
        }
        internal NnmRelease CachePublishedRelease(IDictionary<string,object> data,string requested)
        {
            var release=ParsePublishedRelease(data,requested);
            // Only metadata obtained from the official endpoint enters this cache. Asset
            // length and SHA-256 still have to match before reuse/extraction.
            if(release.Version!="2.3.0")try{
                string directory=Inside(root,"releases");Directory.CreateDirectory(directory);
                WriteJson(Inside(directory,release.Version+".json"),data);
            }catch(InvalidDataException){}catch(IOException){}catch(UnauthorizedAccessException){}
            return release;
        }
        private NnmRelease CachedRelease(string requested)
        {
            try{
                string directory=Inside(root,"releases");if(!Directory.Exists(directory))return null;
                IEnumerable<string> versions=requested=="latest"?
                    (IEnumerable<string>)Directory.GetFiles(directory,"*.json").Select(Path.GetFileNameWithoutExtension).Where(StableVersion).OrderByDescending(v=>new Version(v)):
                    (StableVersion(requested)?new[]{requested}:new string[0]);
                foreach(string version in versions)try{
                    // The permanent historical receipt remains the baseline for latest.
                    if(requested=="latest"&&new Version(version)<new Version(2,3,0))continue;
                    string path=Inside(directory,version+".json");
                    if(File.Exists(path))return ParsePublishedRelease(ReadJson(path),version);
                }catch(InvalidDataException){}catch(IOException){}catch(UnauthorizedAccessException){}catch(ArgumentException){}catch(InvalidOperationException){}catch(FormatException){}catch(OverflowException){}
            }catch(InvalidDataException){}catch(IOException){}catch(UnauthorizedAccessException){}
            return null;
        }
        internal NnmAsset ManagerUpdate(string runningVersion,CancellationToken cancellation)
        {
            IDictionary<string,object> data;
            if(offline!=null){
                // Only an explicit contained test store may supply simulated Release metadata.
                string fixture=Inside(offline,"nnm-manager-release.json");
                if(!localTest||!File.Exists(fixture))return null;
                data=ReadJson(fixture);
            }else{
                const string endpoint="https://api.github.com/repos/williamstosh/DLSS5-NR-Nexus/releases/latest";
                using(var timeout=CancellationTokenSource.CreateLinkedTokenSource(cancellation)){
                    timeout.CancelAfter(TimeSpan.FromSeconds(8));
                    using(var response=Web.GetAsync(endpoint,timeout.Token).GetAwaiter().GetResult()){
                        response.EnsureSuccessStatusCode();
                        data=Json().DeserializeObject(response.Content.ReadAsStringAsync().GetAwaiter().GetResult()) as IDictionary<string,object>;
                    }
                }
            }
            cancellation.ThrowIfCancellationRequested();
            return SelectManagerUpdate(data,runningVersion);
        }
        internal static NnmAsset SelectManagerUpdate(IDictionary<string,object> data,string runningVersion)
        {
            if(data==null)throw new InvalidDataException("Invalid official Release metadata.");
            if(data.Flag("draft")||data.Flag("prerelease"))return null;
            string tag=data.Str("tag_name");
            if(!System.Text.RegularExpressions.Regex.IsMatch(tag,@"^v\d+\.\d+\.\d+$"))return null;
            string version=tag.Substring(1);
            Version latest,current;
            if(!Version.TryParse(version,out latest)||String.IsNullOrWhiteSpace(runningVersion)||
                !Version.TryParse(runningVersion.Split('-')[0],out current))throw new InvalidDataException("Invalid Manager version.");
            if(latest<current||latest==current&&!runningVersion.Contains("-"))return null;
            string pattern="^NR-Nexus-Manager-v"+System.Text.RegularExpressions.Regex.Escape(version)+@"-[0-9a-fA-F]{8}\.exe$";
            var rows=data.Rows("assets").Where(row=>row.Str("state")=="uploaded").ToList();
            return SelectAsset(rows,version,name=>System.Text.RegularExpressions.Regex.IsMatch(name,pattern),false);
        }
        private static NnmAsset SelectAsset(List<IDictionary<string,object>> rows,string version,Func<string,bool> matches,bool required=true)
        {
            var candidates=rows.Where(r=>matches(r.Str("name"))).ToList();
            if(candidates.Count==0&&!required)return null;
            if(candidates.Count!=1)throw new InvalidDataException("Expected one matching release asset.");
            var row=candidates[0];string name=row.Str("name"),digest=row.Str("digest"),url=row.Str("browser_download_url");
            string expected="https://github.com/williamstosh/DLSS5-NR-Nexus/releases/download/v"+version+"/"+name;
            long bytes=Convert.ToInt64(row.Str("size"));
            if(!Same(url,expected)||!digest.StartsWith("sha256:",StringComparison.OrdinalIgnoreCase)||!Digest(digest.Substring(7))||bytes<=0)
                throw new InvalidDataException("Release asset lacks a verified official digest: "+name);
            return new NnmAsset(name,version,url,digest.Substring(7),bytes);
        }
        internal string CachePath(NnmAsset asset) { return Inside(root,"assets/"+asset.Sha256.ToLowerInvariant()+"/"+asset.Name); }
        private bool Verified(string file,NnmAsset asset,bool force)
        {
            if(!File.Exists(file))return false;
            var info=new FileInfo(file);
            if(info.Length!=asset.Bytes)return false;
            string key=asset.Sha256+":"+info.Length+":"+info.LastWriteTimeUtc.Ticks;
            string previous;
            if(!force&&verified.TryGetValue(file,out previous)&&previous==key)return true;
            if(!Same(Hash(file),asset.Sha256))return false;
            verified[file]=key; return true;
        }
        private string OfflinePath(NnmAsset asset)
        {
            if(offline==null)return null;
            string direct=Inside(offline,asset.Name);
            return File.Exists(direct)?direct:null;
        }
        internal string Available(NnmAsset asset)
        {
            if(asset==null)return null;
            string file=CachePath(asset);
            if(Verified(file,asset,false))return file;
            string input=OfflinePath(asset);
            if(input!=null&&Verified(input,asset,false))return input;
            return null;
        }
        internal NnmAssetPlan Describe(NnmAsset asset)
        {
            if(asset==null)return null;
            string found=Available(asset);
            return new NnmAssetPlan {Name=asset.Name,Version=asset.Version,Bytes=asset.Bytes,
                DownloadBytes=found==null?asset.Bytes:0,Status=found==null?"Download":Same(found,CachePath(asset))?"Cached":"Offline",Sha256=asset.Sha256};
        }
        internal string Acquire(NnmAsset asset,Action<NnmInstallProgress> progress,CancellationToken cancellation)
        {
            if(asset==null)throw new InvalidDataException("The selected release lacks a required asset.");
            cancellation.ThrowIfCancellationRequested();
            string cached=CachePath(asset);
            if(Verified(cached,asset,true))return cached;
            string input=OfflinePath(asset);
            if(input!=null){
                if(!Verified(input,asset,true))throw new InvalidDataException("Offline archive digest or size mismatch: "+asset.Name);
                return input;
            }
            if(offline!=null)throw new FileNotFoundException("Missing verified offline asset: "+asset.Name,asset.Name);
            Directory.CreateDirectory(Path.GetDirectoryName(cached));
            string partial=cached+".part-"+Guid.NewGuid().ToString("N");
            try {
                Report(progress,"Downloading",asset.Name,0,asset.Bytes);
                using(var response=Web.GetAsync(asset.Url,HttpCompletionOption.ResponseHeadersRead,cancellation).GetAwaiter().GetResult()){
                    response.EnsureSuccessStatusCode();
                    var advertised=response.Content.Headers.ContentLength;
                    if(advertised.HasValue&&advertised.Value!=asset.Bytes)throw new InvalidDataException("Asset length differs from official metadata.");
                    using(var stream=response.Content.ReadAsStreamAsync().GetAwaiter().GetResult())
                    using(var file=new FileStream(partial,FileMode.CreateNew,FileAccess.Write,FileShare.None)){
                        byte[] buffer=new byte[256*1024];long received=0;int n;
                        while((n=stream.ReadAsync(buffer,0,buffer.Length,cancellation).GetAwaiter().GetResult())>0){
                            cancellation.ThrowIfCancellationRequested();
                            received+=n;if(received>asset.Bytes)throw new InvalidDataException("Asset exceeds official length.");
                            file.Write(buffer,0,n);Report(progress,"Downloading",asset.Name,received,asset.Bytes);
                        }
                    }
                }
                Report(progress,"Verifying",asset.Name,asset.Bytes,asset.Bytes);
                if(!Verified(partial,asset,true))throw new InvalidDataException("Official asset digest or size mismatch: "+asset.Name);
                cancellation.ThrowIfCancellationRequested();
                if(File.Exists(cached)){
                    if(Verified(cached,asset,true))return cached;
                    // This is only the manager's digest-addressed cache file.
                    // Keep the invalid entry for diagnosis, do not overwrite it silently.
                    throw new InvalidDataException("Invalid cache file; move it away before retrying: "+cached);
                }
                File.Move(partial,cached);
                return cached;
            } finally { if(File.Exists(partial))File.Delete(partial); }
        }
        internal static void Report(Action<NnmInstallProgress> progress,string phase,string item,long bytes=0,long total=0)
        { if(progress!=null)progress(new NnmInstallProgress {Phase=phase,Item=item,Bytes=bytes,Total=total}); }
        internal static IDictionary<string,object> ReadJson(string path)
        { var val=Json().DeserializeObject(File.ReadAllText(path,Encoding.UTF8)) as IDictionary<string,object>; if(val==null)throw new InvalidDataException("Invalid JSON: "+path);return val; }
        internal static void WriteJson(string path,object value)
        {
            string temp=path+".new-"+Guid.NewGuid().ToString("N");File.WriteAllText(temp,Json().Serialize(value),new UTF8Encoding(false));
            try{if(File.Exists(path))File.Replace(temp,path,null);else File.Move(temp,path);}finally{if(File.Exists(temp))File.Delete(temp);}
        }
        private static void ExtractZip(string archive,string destination,bool allowMatching,CancellationToken cancellation)
        {
            var seen=new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            using(var zip=ZipFile.OpenRead(archive)){
                foreach(var entry in zip.Entries){
                    cancellation.ThrowIfCancellationRequested();
                    var name=entry.FullName;
                    if(name.EndsWith("/",StringComparison.Ordinal)){Inside(destination,name.TrimEnd('/'));continue;}
                    if(!seen.Add(name))throw new InvalidDataException("Duplicate archive path: "+name);
                    string file=Inside(destination,name);
                    if(File.Exists(file)){
                        if(!allowMatching||new FileInfo(file).Length!=entry.Length)throw new InvalidDataException("Conflicting assembly file "+name);
                        using(var stream=entry.Open())if(!Same(Hash(stream),Hash(file)))throw new InvalidDataException("Overlapping assembly bytes differ: "+name);
                        continue;
                    }
                    Directory.CreateDirectory(Path.GetDirectoryName(file));
                    using(var stream=entry.Open())using(var output=new FileStream(file,FileMode.CreateNew,FileAccess.Write,FileShare.None))stream.CopyTo(output);
                }
            }
        }
        private static string TempSibling(string path) { return Path.Combine(Path.GetDirectoryName(path),".new-"+Guid.NewGuid().ToString("N").Substring(0,16)); }
        private static void RemoveOwnedTemp(string parent,string path)
        {
            if(!Directory.Exists(path))return;
            string full=Path.GetFullPath(path), baseDir=Path.GetFullPath(parent).TrimEnd('\\')+"\\";
            if(!full.StartsWith(baseDir,StringComparison.OrdinalIgnoreCase)||!Path.GetFileName(full).Contains(".new-"))
                throw new InvalidOperationException("Refusing unowned cache cleanup.");
            Directory.Delete(full,true);
        }
        internal string PrivateShell(Action<NnmInstallProgress> progress,CancellationToken cancellation)
        {
            string archive=Acquire(Runtime,progress,cancellation);
            string destination=Inside(root,"runtime/"+Runtime.Sha256.Substring(0,16).ToLowerInvariant());
            string exe=Inside(destination,"pwsh.exe");
            // Verify every extracted entry when reusing a runtime. The cache receipt
            // is not allowed to substitute for the official archive digest.
            if(!Directory.Exists(destination)){
                string stage=TempSibling(destination);
                Directory.CreateDirectory(stage);
                try{ExtractZip(archive,stage,false,cancellation);Directory.Move(stage,destination);}
                finally{RemoveOwnedTemp(Path.GetDirectoryName(destination),stage);}
            }
            using(var zip=ZipFile.OpenRead(archive))foreach(var e in zip.Entries){
                cancellation.ThrowIfCancellationRequested();
                if(e.FullName.EndsWith("/",StringComparison.Ordinal))continue;
                string file=Inside(destination,e.FullName);
                if(!File.Exists(file)||new FileInfo(file).Length!=e.Length)throw new InvalidDataException("Private PowerShell cache incomplete: "+e.FullName);
                using(var stream=e.Open())if(!Same(Hash(stream),Hash(file)))throw new InvalidDataException("Private PowerShell cache changed: "+e.FullName);
            }
            if(!File.Exists(exe))throw new InvalidDataException("Private PowerShell executable missing.");
            return exe;
        }

        private void ValidateManifest(NnmRelease release,IDictionary<string,object> doc)
        {
            if(doc.Str("schema")!="1"||doc.Str("version")!=release.Version)throw new InvalidDataException("Unsupported release manifest.");
            foreach(var pair in new[]{new {Key="full",Asset=release.Full},new {Key="core",Asset=release.Core}}){
                var row=doc.Obj(pair.Key);
                if(row.Str("name")!=pair.Asset.Name||!Same(row.Str("sha256"),pair.Asset.Sha256)||Convert.ToInt64(row.Str("bytes"))!=pair.Asset.Bytes)
                    throw new InvalidDataException("Release manifest/archive version mismatch.");
            }
        }
        private static bool ValidRow(string path,IDictionary<string,object> row)
        {
            if(!File.Exists(path)||new FileInfo(path).Length!=Convert.ToInt64(row.Str("bytes")))return false;
            return Digest(row.Str("sha256"))&&Same(Hash(path),row.Str("sha256"));
        }
        private string Assembly(NnmRelease release,bool bridge){return Inside(root,"assemblies/"+release.Version+"-"+release.Identity+(bridge?"-bridge":"-native"));}
        private Dictionary<string,string> FindRuntimeInputs(IDictionary<string,object> manifest)
        {
            var shared=manifest.Rows("files").Where(r=>r.Str("source")!="").ToList();
            var output=new Dictionary<string,string>(StringComparer.Ordinal);
            string stages=Inside(root,"assemblies");
            if(!Directory.Exists(stages))return output;
            foreach(string dir in Directory.GetDirectories(stages)){
                // Only completed verified assemblies qualify; individual runtime
                // bytes are independently revalidated against the new manifest.
                if(!File.Exists(Path.Combine(dir,".nnm-complete.json")))continue;
                foreach(var row in shared){
                    string name=row.Str("path");if(output.ContainsKey(name))continue;
                    string path=Inside(dir,name);if(ValidRow(path,row))output[name]=path;
                }
            }
            return output;
        }
        internal NnmAsset ChooseBase(NnmRelease release,bool bridge)
        {
            string stage=Assembly(release,bridge);
            if(File.Exists(Path.Combine(stage,".nnm-complete.json")))return null;
            string manifestFile=Available(release.Manifest);
            if(manifestFile!=null){
                var doc=ReadJson(manifestFile);ValidateManifest(release,doc);
                var shared=doc.Rows("files").Where(r=>r.Str("source")!="").ToList();
                if(FindRuntimeInputs(doc).Count==shared.Count)return release.Core;
            }
            return release.Full;
        }
        internal string PreparePackage(NnmRelease release,bool bridge,string engineRoot,Action<NnmInstallProgress> progress,CancellationToken cancellation)
        {
            var manifest=ReadJson(Acquire(release.Manifest,progress,cancellation));ValidateManifest(release,manifest);
            string destination=Assembly(release,bridge);
            var rows=manifest.Rows("files").ToList();
            if(File.Exists(Path.Combine(destination,".nnm-complete.json"))){
                foreach(var r in rows)if(!ValidRow(Inside(destination,r.Str("path")),r))throw new InvalidDataException("Cached assembled payload differs: "+r.Str("path"));
                if(bridge)OverlayBridge(destination,engineRoot,release);
                return destination;
            }
            if(Directory.Exists(destination))throw new InvalidDataException("Incomplete assembly requires review: "+destination);
            Directory.CreateDirectory(Path.GetDirectoryName(destination));
            string stage=TempSibling(destination);Directory.CreateDirectory(stage);
            try {
                var shared=rows.Where(r=>r.Str("source")!="").ToList();var runtime=FindRuntimeInputs(manifest);
                bool eligible=runtime.Count==shared.Count;
                if(eligible){
                    try {
                        ExtractZip(Acquire(release.Core,progress,cancellation),stage,false,cancellation);
                        foreach(var pair in runtime){
                            string file=Inside(stage,pair.Key);Directory.CreateDirectory(Path.GetDirectoryName(file));File.Copy(pair.Value,file,false);
                        }
                        foreach(var row in rows)if(!ValidRow(Inside(stage,row.Str("path")),row))throw new InvalidDataException("Core reassembly mismatch: "+row.Str("path"));
                    } catch {
                        cancellation.ThrowIfCancellationRequested();
                        RemoveOwnedTemp(Path.GetDirectoryName(destination),stage);Directory.CreateDirectory(stage);eligible=false;
                    }
                }
                if(!eligible)ExtractZip(Acquire(release.Full,progress,cancellation),stage,false,cancellation);
                foreach(var row in rows)if(!ValidRow(Inside(stage,row.Str("path")),row))throw new InvalidDataException("Release payload mismatch: "+row.Str("path"));
                if(bridge){
                    ExtractZip(Acquire(release.Bridge,progress,cancellation),stage,true,cancellation);
                    OverlayBridge(stage,engineRoot,release);
                }else if(eligible){
                    // Native Core needs only the same verified native payload table.
                    // Derive it from the authenticated Full/Core manifest, not files
                    // in the game or an unrelated release.
                    var payload=rows.Where(r=>r.Str("path").StartsWith("NR-Nexus/",StringComparison.Ordinal)||r.Str("path")=="renodx-dlss5.addon64"||r.Str("path")=="reshade-shaders/Shaders/NR Nexus.fx")
                        .Select(r=>new Dictionary<string,object>{{"path",r.Str("path")},{"sha256",r.Str("sha256")}}).ToArray();
                    string path=Inside(stage,"Vulkan/PAYLOAD.json");Directory.CreateDirectory(Path.GetDirectoryName(path));WriteJson(path,payload);
                }
                WriteJson(Path.Combine(stage,".nnm-complete.json"),new {version=release.Version,manifestSha256=release.Manifest.Sha256,baseAsset=(eligible?release.Core:release.Full).Name,bridge=bridge});
                Directory.Move(stage,destination);return destination;
            }finally{RemoveOwnedTemp(Path.GetDirectoryName(destination),stage);}
        }
        private static void OverlayBridge(string stage,string engineRoot,NnmRelease release)
        {
            string path=Inside(stage,"Bridge/PAYLOAD.json");
            var doc=ReadJson(path);
            if(doc.Str("schema")!="2"||doc.Str("version")!=release.Version||!Same(doc.Str("fullSha256"),release.Full.Sha256)||!Same(doc.Str("coreSha256"),release.Core.Sha256))
                throw new InvalidDataException("Bridge is not paired with the selected official release.");
            var rows=doc.Rows("files").ToList();
            foreach(var row in rows){
                string relative=row.Str("path"),file=Inside(stage,relative);
                // The current manager explicitly supplies the compatible transaction scripts
                // for the historical release; its immutable official binary identity remains.
                if(relative=="Bridge/Manage.ps1"||relative=="Bridge/Inspect.ps1"){
                    string source=Inside(engineRoot,relative);
                    File.WriteAllBytes(file,File.ReadAllBytes(source));
                    row["sha256"]=Hash(file);row["bytes"]=new FileInfo(file).Length;
                }else if(!ValidRow(file,row))throw new InvalidDataException("Bridge payload mismatch: "+relative);
            }
            WriteJson(path,doc);
        }
    }
}

