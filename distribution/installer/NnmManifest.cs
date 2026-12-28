using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Web.Script.Serialization;

namespace NexusSetup
{
    // Independent, optional consumption of published RHI metadata. No GPL source
    // or database snapshot is embedded in this MIT executable. Local observations
    // and actual installation contracts take precedence over public hints.
    public sealed class NnmManifest
    {
        public const string Source="https://raw.githubusercontent.com/RankFTW/RHI/main/manifest-v2.json";
        public const string License="https://github.com/RankFTW/RHI/blob/main/LICENSE";
        readonly IDictionary<string,object> document;
        public readonly string Version;
        private NnmManifest(IDictionary<string,object> data)
        {
            document=data;object value;Version=data.TryGetValue("version",out value)?Convert.ToString(value):"";
            if(String.IsNullOrWhiteSpace(Version))throw new InvalidDataException("Unsupported manifest format.");
        }
        public static NnmManifest Parse(string json)
        {
            if(json==null||json.Length>16*1024*1024)throw new InvalidDataException("Invalid manifest size.");
            var data=new JavaScriptSerializer{MaxJsonLength=16*1024*1024,RecursionLimit=32}.DeserializeObject(json) as IDictionary<string,object>;
            if(data==null)throw new InvalidDataException("Invalid manifest.");
            return new NnmManifest(data);
        }
        public static NnmManifest Load(string cache,bool refresh)
        {
            string path=Path.Combine(cache,"rhi-public-manifest.json");
            if(refresh){
                try{
                    var request=(HttpWebRequest)WebRequest.Create(Source);
                    request.AllowAutoRedirect=false;request.Timeout=8000;request.ReadWriteTimeout=8000;request.UserAgent="NR-Nexus-Manager";
                    using(var response=(HttpWebResponse)request.GetResponse())
                    using(var stream=response.GetResponseStream())
                    using(var buffer=new MemoryStream()){
                        var bytes=new byte[8192];int count;
                        while((count=stream.Read(bytes,0,bytes.Length))>0){buffer.Write(bytes,0,count);if(buffer.Length>16*1024*1024)throw new InvalidDataException("Manifest too large.");}
                        string data=System.Text.Encoding.UTF8.GetString(buffer.ToArray());var result=Parse(data);
                        Directory.CreateDirectory(cache);string temp=path+"."+Guid.NewGuid().ToString("N");
                        File.WriteAllText(temp,data,new System.Text.UTF8Encoding(false));
                        if(File.Exists(path))File.Replace(temp,path,null);else File.Move(temp,path);
                        return result;
                    }
                } catch(WebException){} catch(IOException){} catch(UnauthorizedAccessException){} catch(ArgumentException){} catch(InvalidOperationException){}
            }
            try{return File.Exists(path)?Parse(File.ReadAllText(path)):null;}catch(IOException){return null;}catch(UnauthorizedAccessException){return null;}catch(ArgumentException){return null;}catch(InvalidOperationException){return null;}
        }
        private string Hint(string section,GameEntry game)
        {
            object map,value;
            IDictionary<string,object> rows;
            if(game==null||!document.TryGetValue(section,out map)||(rows=map as IDictionary<string,object>)==null)return null;
            // Exact name first. Only a unique case-insensitive entry can match.
            if(!rows.TryGetValue(game.Name,out value)){
                var matches=rows.Where(x=>String.Equals(x.Key,game.Name,StringComparison.OrdinalIgnoreCase)).ToArray();
                if(matches.Length!=1)return null;value=matches[0].Value;
            }
            var s=value as string;return s!=null&&s.Length<=512?s:null;
        }
        public string Engine(GameEntry game){return Hint("engineHintOverrides",game)??Hint("engineOverrides",game);}
        public string ApiHint(GameEntry game){return Hint("graphicsApiOverrides",game);}
        public string BitnessHint(GameEntry game)
        {
            if(game==null)return null;
            Func<string,bool> listed=key=>{
                object value;
                return document.TryGetValue(key,out value)&&value is object[]&&((object[])value).OfType<string>().Any(x=>String.Equals(x,game.Name,StringComparison.OrdinalIgnoreCase));
            };
            bool x86=listed("thirtyTwoBitGames"),x64=listed("sixtyFourBitGames");
            return x86==x64?null:x86?"x86":"x64";
        }
        public string SourceHint(GameEntry game)
        {
            var parts=new[]{ApiHint(game),BitnessHint(game),Engine(game)}.Where(x=>!String.IsNullOrEmpty(x)).ToArray();
            return parts.Length==0?null:"RHI manifest "+Version+" (hint): "+String.Join(" · ",parts);
        }
        public List<NnmGameTarget> CandidateHints(GameEntry game)
        {
            var results=new List<NnmGameTarget>();
            if(game==null||!Directory.Exists(game.Root))return results;
            string exeName=Hint("launchExeOverrides",game);
            bool named=!String.IsNullOrEmpty(exeName);
            if(named&&(Path.GetFileName(exeName)!=exeName||!exeName.EndsWith(".exe",StringComparison.OrdinalIgnoreCase)))return results;
            string paths=String.Join("|",new[]{Hint("installPathMigrations",game),Hint("installPathOverrides",game)}.Where(x=>x!=null));
            if(String.IsNullOrEmpty(paths)&&!named)return results;
            foreach(string raw in paths.Split('|')){
                try{
                    string relative=raw.Trim();
                    if(Path.IsPathRooted(relative)||relative.Contains(":")||relative.Split('\\','/').Any(x=>x==".."||x=="."))continue;
                    string root=Path.GetFullPath(game.Root).TrimEnd('\\');
                    string directory=Path.GetFullPath(Path.Combine(root,relative));
                    if(!String.Equals(directory,root,StringComparison.OrdinalIgnoreCase)&&!directory.StartsWith(root+"\\",StringComparison.OrdinalIgnoreCase))continue;
                    if(!Directory.Exists(directory))continue;
                    bool link=false;for(string p=directory;!String.Equals(p,root,StringComparison.OrdinalIgnoreCase);p=Path.GetDirectoryName(p)){
                        if(p==null||(File.GetAttributes(p)&FileAttributes.ReparsePoint)!=0){link=true;break;}
                    }
                    if(link)continue;
                    IEnumerable<string> files=named?new[]{Path.Combine(directory,exeName)}:NnmLibrary.EnumerateExecutables(directory,0);
                    foreach(var exe in files){
                        if(!File.Exists(exe)||(File.GetAttributes(exe)&FileAttributes.ReparsePoint)!=0||results.Any(x=>String.Equals(x.Exe,exe,StringComparison.OrdinalIgnoreCase)))continue;
                        results.Add(new NnmGameTarget{Game=game,Exe=exe,Api="Auto",Evidence="RHI manifest "+Version+" (hint)"});
                    }
                }catch(ArgumentException){}catch(IOException){}catch(UnauthorizedAccessException){}
            }
            return results;
        }
    }
}