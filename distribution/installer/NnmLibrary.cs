using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Net;
using System.Threading.Tasks;
using System.Windows.Media.Imaging;
using Microsoft.Win32;

namespace NexusSetup
{
    public sealed class NnmGameTarget
    {
        public GameEntry Game;
        public string Exe, Api = "Auto", Evidence;
        public override string ToString() { return Path.GetFileName(Exe) + (Api == "Auto" ? "" : " · " + Api); }
    }

    // Store metadata narrows the candidate list only. InstallService determines the
    // real architecture, renderer, owner and route from the same Bridge contract.
    public static class NnmLibrary
    {
        public static List<GameEntry> Scan(string fixture = null)
        {
            if (fixture == null) return Catalog.ListGames();
            return Catalog.ReadSteam(Path.Combine(fixture, "Steam"))
                .Concat(Catalog.ReadEpic(Path.Combine(fixture, "Epic")))
                .Concat(Catalog.ReadXbox(Path.Combine(fixture, "Xbox")))
                .OrderBy(x => x.Name, StringComparer.CurrentCultureIgnoreCase).ToList();
        }

        public static List<NnmGameTarget> Candidates(GameEntry game, NnmManifest manifest = null)
        {
            var list = new List<NnmGameTarget>();
            if (game == null || !Directory.Exists(game.Root)) return list;
            Action<string,string,string> add = (file, api, evidence) => {
                try {
                    string absolute = Path.GetFullPath(Path.Combine(game.Root,file));
                    string root = Path.GetFullPath(game.Root).TrimEnd('\\') + "\\";
                    if (!absolute.StartsWith(root,StringComparison.OrdinalIgnoreCase) || !File.Exists(absolute) ||
                        !String.Equals(Path.GetExtension(absolute),".exe",StringComparison.OrdinalIgnoreCase)) return;
                    for (string p = absolute; !String.Equals(p,root.TrimEnd('\\'),StringComparison.OrdinalIgnoreCase); p=Path.GetDirectoryName(p)) {
                        if (p == null || (File.GetAttributes(p) & FileAttributes.ReparsePoint) != 0) return;
                    }
                    if (!list.Any(x => String.Equals(x.Exe,absolute,StringComparison.OrdinalIgnoreCase) && x.Api == api))
                        list.Add(new NnmGameTarget {Game=game,Exe=absolute,Api=api,Evidence=evidence});
                } catch (IOException) {} catch (UnauthorizedAccessException) {} catch (ArgumentException) {}
            };
            foreach (var mode in (game.Launches.Count==0?GameSelection.Choices(game):new List<GameMode>()))
                add(mode.Exe,mode.Api=="Vulkan" ? "Vulkan" : "Auto","Local launch hint");
            foreach (var launch in game.Launches)
                add(launch.Exe,launch.Mode=="Vulkan" ? "Vulkan" : "Auto","Store launch record");
            if (game.Store=="Steam") {
                var choices=Catalog.ReadSteamLaunchChoices(game);
                foreach(var choice in choices)
                    if(choice.HasExecutableDeclaration && !String.IsNullOrEmpty(choice.Executable))
                        foreach(string p in EnumerateExecutables(game.Root,4).Where(p=>String.Equals(Path.GetFileName(p),choice.Executable,StringComparison.OrdinalIgnoreCase)))
                            add(p,"Auto","Steam launch declaration");
            }
            if (list.Count==0)
                foreach(string p in EnumerateExecutables(game.Root,4))
                    add(p,"Auto","Local EXE candidate");
            if(manifest!=null){
                var hints=manifest.CandidateHints(game);
                foreach(var hint in hints)if(!list.Any(x=>String.Equals(x.Exe,hint.Exe,StringComparison.OrdinalIgnoreCase)))list.Add(hint);
                list=list.OrderByDescending(x=>hints.Any(h=>String.Equals(h.Exe,x.Exe,StringComparison.OrdinalIgnoreCase))).ToList();
            }
            return list;
        }

        // A bounded inventory under the game folder, not a disk-wide executable
        // search. Multiple candidates stay visible for explicit player selection.
        internal static IEnumerable<string> EnumerateExecutables(string root,int depth)
        {
            var queue=new Queue<Tuple<string,int>>();
            queue.Enqueue(Tuple.Create(root,0));
            int visited=0, yielded=0;
            while(queue.Count>0 && visited++<384 && yielded<96) {
                var item=queue.Dequeue();
                string[] files, dirs;
                try {
                    if ((File.GetAttributes(item.Item1)&FileAttributes.ReparsePoint)!=0) continue;
                    files=Directory.GetFiles(item.Item1,"*.exe");dirs=item.Item2<depth?Directory.GetDirectories(item.Item1):new string[0];
                } catch(IOException){continue;} catch(UnauthorizedAccessException){continue;}
                foreach(string path in files) {
                    string n=Path.GetFileNameWithoutExtension(path).ToLowerInvariant();
                    if(n.Contains("uninstall")||n.Contains("crashreport")||n.Contains("redist")||n=="setup"||n=="install"||n=="unitycrashhandler64"||
                       n=="reshade_setup"||n=="nr-nexus-carrier"||n=="nexus-presentmon")continue;
                    yield return path;if(++yielded>=96)yield break;
                }
                foreach(string dir in dirs) {
                    string name=Path.GetFileName(dir).ToLowerInvariant();
                    if(name=="_commonredist"||name=="redist"||name=="prerequisites"||name=="nr-nexus"||name=="nr-nexus-carrier"||name=="support")continue;
                    queue.Enqueue(Tuple.Create(dir,item.Item2+1));
                }
            }
        }

        public static NnmGameTarget Manual(string exe)
        {
            string absolute=Path.GetFullPath(exe);
            if(!File.Exists(absolute)||!String.Equals(Path.GetExtension(absolute),".exe",StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Select an existing game EXE.");
            return new NnmGameTarget {Exe=absolute,Api="Auto",Evidence="Manual selection",
                Game=new GameEntry {Name=Path.GetFileNameWithoutExtension(absolute),Root=Path.GetDirectoryName(absolute),Store="Manual",Id=absolute}};
        }

        // Cache-only: Steam's own local artwork for its installed AppID. No
        // external account session or app-data redistribution is necessary.
        public static BitmapSource Artwork(GameEntry game,bool hero,int width,string cache=null,bool allowNetwork=false)
        {
            uint id;
            if(game==null||game.Store!="Steam"||!UInt32.TryParse(game.Id,out id))return null;
            var roots=new List<string>();
            using(var key=Registry.CurrentUser.OpenSubKey(@"Software\Valve\Steam"))
                if(key!=null) foreach(string name in new[]{"SteamPath","InstallPath"}) {
                    string value=key.GetValue(name) as string;if(!String.IsNullOrEmpty(value))roots.Add(value);
                }
            var headerFallbacks=new List<string>();
            foreach(string root in roots.Distinct(StringComparer.OrdinalIgnoreCase)) {
                string steamCache=Path.Combine(root,"appcache","librarycache");
                string dir=Path.Combine(steamCache,game.Id);
                var names=hero?new[]{"library_hero.jpg","library_hero.png"}:new[]{"library_capsule.jpg","library_capsule.png","library_600x900.jpg","library_600x900.png","library_header.jpg","header.jpg"};
                var children=new List<string>();
                try {
                    if(Directory.Exists(dir))children.AddRange(Directory.GetDirectories(dir).Take(12));
                }catch(IOException){}catch(UnauthorizedAccessException){}
                var paths=names.SelectMany(name=>new[]{Path.Combine(dir,name),Path.Combine(steamCache,game.Id+"_"+name)}).ToList();
                if(hero){
                    paths=HeroCandidates(steamCache,game.Id,children);
                    foreach(string name in new[]{"library_header.jpg","header.jpg"}){
                        headerFallbacks.Add(Path.Combine(dir,name));headerFallbacks.Add(Path.Combine(steamCache,game.Id+"_"+name));
                        headerFallbacks.AddRange(children.Select(child=>Path.Combine(child,name)));
                    }
                }else foreach(string child in children)paths.AddRange(names.Select(name=>Path.Combine(child,name)));
                var bitmap=ReadArtworkFile(paths,hero?0:width);
                if(bitmap!=null)return bitmap;
            }
            // Optional direct public store artwork display; never distribute this
            // cache with the Manager, and never use generated concept assets.
            if(String.IsNullOrEmpty(cache))return ReadArtworkFile(headerFallbacks,0);
            string dirCache=Path.Combine(cache,"artwork"),suffix=hero?"hero":"cover";
            string artFile=Path.Combine(dirCache,id+"-"+suffix+".jpg");
            try {
                if(File.Exists(artFile))return Decode(File.ReadAllBytes(artFile),hero?0:width);
                if(!allowNetwork)return ReadArtworkFile(headerFallbacks,0);
                string artwork=hero?"library_hero.jpg":"library_600x900.jpg";
                string endpoint="https://cdn.cloudflare.steamstatic.com/steam/apps/"+id+"/"+artwork;
                var req=(HttpWebRequest)WebRequest.Create(endpoint);req.Timeout=5000;req.ReadWriteTimeout=5000;req.AllowAutoRedirect=false;
                using(var response=(HttpWebResponse)req.GetResponse())using(var data=response.GetResponseStream())using(var memory=new MemoryStream()){
                    byte[] b=new byte[16384];int count;
                    while((count=data.Read(b,0,b.Length))>0){memory.Write(b,0,count);if(memory.Length>8*1024*1024)return null;}
                    var payload=memory.ToArray();var bitmap=Decode(payload,hero?0:width);
                    if(bitmap==null)return null;
                    Directory.CreateDirectory(dirCache);
                    if(Directory.GetFiles(dirCache,"*.jpg").Length<512){File.WriteAllBytes(artFile,payload);File.WriteAllText(artFile+".source",endpoint);}
                    return bitmap;
                }
            } catch(IOException){} catch(WebException){} catch(UnauthorizedAccessException){} catch(NotSupportedException){}
            return ReadArtworkFile(headerFallbacks,0);
        }
        internal static List<string> HeroCandidates(string steamCache,string id,IEnumerable<string> children)
        {
            string dir=Path.Combine(steamCache,id);
            var directories=new[]{dir}.Concat(children).ToArray();
            var paths=new List<string>();
            // Prefer the actual banner in any cache subdirectory before considering a small header.
            foreach(string name in new[]{"library_hero.jpg","library_hero.png"}){
                paths.Add(Path.Combine(dir,name));paths.Add(Path.Combine(steamCache,id+"_"+name));
                paths.AddRange(directories.Skip(1).Select(child=>Path.Combine(child,name)));
            }
            foreach(string directory in directories)try{
                if(Directory.Exists(directory))paths.AddRange(Directory.EnumerateFiles(directory,"library_hero_*").Where(file=>{
                    string name=Path.GetFileNameWithoutExtension(file);string ext=Path.GetExtension(file);
                    return name.IndexOf("_blur",StringComparison.OrdinalIgnoreCase)<0 &&
                        (ext.Equals(".jpg",StringComparison.OrdinalIgnoreCase)||ext.Equals(".png",StringComparison.OrdinalIgnoreCase));
                }).OrderBy(x=>x,StringComparer.OrdinalIgnoreCase));
            }catch(IOException){}catch(UnauthorizedAccessException){}
            return paths;
        }
        static BitmapSource ReadArtworkFile(IEnumerable<string> paths,int width)
        {
            foreach(string file in paths)try{
                var info=new FileInfo(file);
                if(!info.Exists||info.Length>40L*1024*1024)continue;
                using(var stream=info.OpenRead()){
                    var bitmap=new BitmapImage();bitmap.BeginInit();bitmap.CacheOption=BitmapCacheOption.OnLoad;
                    if(width>0)bitmap.DecodePixelWidth=Math.Max(64,width);
                    bitmap.StreamSource=stream;bitmap.EndInit();bitmap.Freeze();return bitmap;
                }
            }catch(IOException){}catch(UnauthorizedAccessException){}catch(NotSupportedException){}catch(System.Runtime.InteropServices.COMException){}
            return null;
        }
        static BitmapSource Decode(byte[] bytes,int width)
        {
            using(var stream=new MemoryStream(bytes)){
                var image=new BitmapImage();image.BeginInit();image.CacheOption=BitmapCacheOption.OnLoad;if(width>0)image.DecodePixelWidth=Math.Max(64,width);image.StreamSource=stream;image.EndInit();image.Freeze();return image;
            }
        }
    }
}