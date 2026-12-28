using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using NexusSetup;

internal static class ReleaseCacheFixture
{
    static int checks;
    static void Check(string label, bool passed) {
        if(!passed)throw new Exception("FAIL "+label);
        ++checks;Console.WriteLine("PASS "+label);
    }
    static bool Throws<T>(Action f) where T:Exception { try{f();return false;}catch(T){return true;} }
    static Dictionary<string,object> Asset(string version,string name,string payload) {
        return new Dictionary<string,object>{{"name",name},{"digest","sha256:"+NnmAssets.HashText(payload)},{"size",System.Text.Encoding.UTF8.GetByteCount(payload)},
            {"browser_download_url","https://github.com/williamstosh/DLSS5-NR-Nexus/releases/download/v"+version+"/"+name},{"state","uploaded"}};
    }
    static Dictionary<string,object> Document(string v) {
        return new Dictionary<string,object>{{"tag_name","v"+v},{"draft",false},{"prerelease",false},{"assets",new[]{
            Asset(v,"RHI-Nexus-v"+v+"-manifest.json","manifest-"+v),Asset(v,"RHI-Nexus-v"+v+"-core.zip","core-"+v),
            Asset(v,"NR-Nexus-v"+v+"-aabbccdd-windows-x64.zip","full-"+v),Asset(v,"Bridge-Nexus-v"+v+"-aabbccdd.zip","bridge-"+v)}}};
    }
    public static int Main(string[] args) {
        string root=Path.Combine(args[0],"cache"),offline=Path.Combine(args[0],"offline");
        Directory.CreateDirectory(root);Directory.CreateDirectory(offline);
        var ct=CancellationToken.None;
        Func<NnmAssets> fresh=()=>new NnmAssets(root,offline);
        Check("fresh offline latest uses pinned historical receipt",fresh().Release(null,ct).Version=="2.3.0");
        Check("unknown explicit offline version fails without network",Throws<FileNotFoundException>(()=>fresh().Release("2.4.0",ct)));
        // Synthetic GitHub-shaped response exercises the exact production validation and persistence entry.
        // It is a fixture only, not a real published release.
        var writer=new NnmAssets(root,null);
        var seed=writer.CachePublishedRelease(Document("2.4.0"),"latest");
        Check("validated metadata persisted by version",File.Exists(Path.Combine(root,"releases","2.4.0.json")));
        var after=fresh().Release(null,ct);
        Check("restart offline latest retains selected newer release",after.Version=="2.4.0"&&after.Identity==seed.Identity);
        Check("restart exact newer metadata stays bound to matching assets",after.Full.Name==seed.Full.Name&&after.Core.Sha256==seed.Core.Sha256&&after.Manifest.Sha256==seed.Manifest.Sha256&&after.Bridge.Sha256==seed.Bridge.Sha256);
        Check("offline explicit v-prefixed exact version",fresh().Release("v2.4.0",ct).Identity==seed.Identity);
        Check("explicit historical version remains pinned",fresh().Release("2.3.0",ct).Version=="2.3.0");
        var cache=writer.CachePath(seed.Full);Directory.CreateDirectory(Path.GetDirectoryName(cache));File.WriteAllText(cache,"full-2.4.0");
        var provider=fresh();var selected=provider.Release(null,ct);
        Check("verified cached archive retained across restart",provider.Available(selected.Full)==cache&&provider.Describe(selected.Full).DownloadBytes==0&&provider.Acquire(selected.Full,null,ct)==cache);
        File.WriteAllText(cache,"bad!2.4.0");
        Check("corrupt archive does not inherit metadata trust",fresh().Available(seed.Full)==null);
        Check("corrupt offline archive cannot execute",Throws<FileNotFoundException>(()=>fresh().Acquire(seed.Full,null,ct)));
        File.WriteAllText(Path.Combine(offline,seed.Full.Name),"full-2.4.0");
        Check("valid imported same-version asset accepted",fresh().Acquire(seed.Full,null,ct)==Path.Combine(offline,seed.Full.Name));
        Check("missing matching asset remains missing",Throws<FileNotFoundException>(()=>fresh().Acquire(seed.Bridge,null,ct)));
        writer.CachePublishedRelease(Document("2.10.0"),"2.10.0");
        Check("latest cache uses numerical stable version order",fresh().Release(null,ct).Version=="2.10.0");
        Check("older exact version never mixes newer assets",fresh().Release("2.4.0",ct).Bridge.Name==seed.Bridge.Name);
        var invalid=Document("2.11.0");invalid["draft"]=true;
        Check("draft metadata not persisted",Throws<InvalidDataException>(()=>writer.CachePublishedRelease(invalid,"latest"))&&!File.Exists(Path.Combine(root,"releases","2.11.0.json")));
        invalid=Document("2.11.0");invalid["prerelease"]=true;
        Check("prerelease metadata not persisted",Throws<InvalidDataException>(()=>writer.CachePublishedRelease(invalid,"latest")));
        Check("wrong exact release identity rejected",Throws<InvalidDataException>(()=>writer.CachePublishedRelease(Document("2.11.0"),"2.12.0")));
        invalid=Document("2.11.0");var entries=(Dictionary<string,object>[])invalid["assets"];entries[0]["browser_download_url"]="https://example.invalid/not-official";
        Check("foreign asset URL rejected",Throws<InvalidDataException>(()=>writer.CachePublishedRelease(invalid,"latest")));
        invalid=Document("2.11.0");((Dictionary<string,object>[])invalid["assets"])[0]["digest"]="";
        Check("missing digest rejected",Throws<InvalidDataException>(()=>writer.CachePublishedRelease(invalid,"latest")));
        File.WriteAllText(Path.Combine(root,"releases","2.12.0.json"),"not json");
        NnmAssets.WriteJson(Path.Combine(root,"releases","2.13.0.json"),Document("2.14.0"));
        Check("malformed metadata and file/tag mismatch ignored in latest",fresh().Release(null,ct).Version=="2.10.0");
        Check("unusable exact cache version never silently falls back",Throws<FileNotFoundException>(()=>fresh().Release("2.13.0",ct)));
        File.WriteAllText(Path.Combine(root,"releases","2.10.0.json"),"not json");
        Check("fallback chooses last still-valid newer cached release",fresh().Release(null,ct).Version=="2.4.0");
        File.WriteAllText(Path.Combine(root,"releases","2.4.0.json"),"not json");
        Check("fallback to pinned historical receipt only if no valid cache",fresh().Release(null,ct).Version=="2.3.0");
        var cts=new CancellationTokenSource();cts.Cancel();
        Check("cancelled offline lookup remains cancelled",Throws<OperationCanceledException>(()=>fresh().Release("2.4.0",cts.Token)));
        Console.WriteLine("PASS TOTAL "+checks);return 0;
    }
}
