using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using System.Threading;
using Row = System.Collections.Generic.IDictionary<string,object>;

namespace NexusSetup
{
    // Offline historical Learn projection. Installation state is never an NR,
    // SR or FG consumer. The same sidecar and event stamp are shared with the
    // in-game history header contract via the existing immutable contribution store.
    internal static class NnmCommunityHistory
    {
        static readonly string[] Fields = { "motion", "depth", "camera", "jitter", "reset", "history",
            "hudless", "ui", "layers", "dimensions", "pass", "sr", "color" };

        static Row Obj(params object[] pairs)
        {
            var value = new Dictionary<string,object>();
            for (int i=0; i<pairs.Length; i+=2) value.Add((string)pairs[i], pairs[i+1]);
            return value;
        }

        static object Get(Row value, string key)
        {
            object result;
            return value != null && value.TryGetValue(key, out result) ? result : null;
        }

        static string Text(Row value, string key)
        {
            return Get(value, key) as string ?? "";
        }

        static bool Hex(string value, int count)
        {
            return value != null && Regex.IsMatch(value, @"\A[0-9a-f]{" + count + @"}\z");
        }

        static string Hash(string value)
        {
            return NnmAssets.HashText(value).ToLowerInvariant();
        }

        static string Compact(object value) { return NnmDatabase.Canonical(value); }

        // Catalog::Fold is ASCII only, including for a UTF-8 filename.
        static string Fold(string name)
        {
            return String.Concat(name.Select(c => c >= 'A' && c <= 'Z' ? (char)(c+'a'-'A') : c));
        }

        static string Key(Row tuple)
        {
            return Hash(Fold(Text(tuple,"executable")) + "|" + Text(tuple,"app_id") + "|" + Text(tuple,"exe_version"));
        }

        static bool UInt(object input)
        {
            return (input is int || input is long) && Convert.ToInt64(input) >= 0 &&
                Convert.ToInt64(input) <= UInt32.MaxValue;
        }

        static Row Read(string path, bool learned = false)
        {
            if (!File.Exists(path)) return null;
            using (var file = File.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete)) {
                var bytes = NnmDatabaseCache.ReadBounded(file, NnmDatabase.MaxBytes);
                return learned ? NnmDatabase.ParseObject(bytes, bytes.Length) :
                    NnmDatabase.ParseObject(NnmDatabase.Utf8.GetBytes("{\"schema_version\":1,\"data\":" +
                        NnmDatabase.Utf8.GetString(bytes) + "}"), bytes.Length+32).Obj("data");
            }
        }

        static IDisposable Lock(string root)
        {
            Directory.CreateDirectory(root);
            var watch = System.Diagnostics.Stopwatch.StartNew();
            while (true) {
                try { return File.Open(Path.Combine(root, "contribution.lock"), FileMode.OpenOrCreate,
                                       FileAccess.ReadWrite, FileShare.None); }
                catch (IOException) {
                    if (watch.ElapsedMilliseconds >= 1000) throw;
                    Thread.Sleep(20);
                }
            }
        }

        static void Write(string path, Row row)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            NnmDatabaseCache.AtomicWrite(path, NnmDatabase.Utf8.GetBytes(Compact(row) + "\n"));
        }

        static bool Exact(Row binding, string key)
        {
            if (binding == null || Get(binding,"conflict") is bool && (bool)binding["conflict"] ||
                !Hex(key,64) || Text(binding,"key") != key || !Object.Equals(Get(binding,"schema"),1) ||
                !NnmDatabase.IsId(Text(binding,"game_id"))) return false;
            var tuple = Get(binding,"tuple") as Row;
            var identity = Get(binding,"identity") as Row;
            return tuple != null && identity != null && Text(tuple,"executable").Length > 0 &&
                Key(tuple) == key && Text(identity,"executable") == Text(tuple,"executable") &&
                Text(identity,"exe_version") == Text(tuple,"exe_version");
        }

        static Row Infer(string key, Row learned, NnmDatabase catalog)
        {
            var build = Text(learned,"producer_build");
            if (catalog == null || build.Length == 0) return null;
            var known = catalog.HistoryProfiles().ToArray();
            Row match = null;
            foreach (var game in known) {
                string app = Text(game,"app_id");
                if (!Regex.IsMatch(app, @"\A[0-9]{1,20}\z") || Regex.IsMatch(app, @"\A7656119[0-9]{10}\z")) continue;
                foreach (string exe in NnmDatabase.ArrayOf(game,"executables")) {
                    var tuple = Obj("executable",exe,"app_id",app,"exe_version",build);
                    if (Key(tuple) != key) continue;
                    // A historical inherited environment ID does not resolve
                    // two games sharing one basename; need an actual manifest.
                    if (known.Count(g => NnmDatabase.ArrayOf(g,"executables").Cast<string>()
                            .Any(name => Fold(name) == Fold(exe))) != 1) continue;
                    var candidate = Obj("schema",1,"key",key,"tuple",tuple,
                        "identity",Obj("executable",exe,"exe_version",build,"catalog_revision",catalog.Version,
                            "matched_by","catalog-and-legacy-key"),
                        "game_id",game["game_id"],"engine",game["engine"],"conflict",false);
                    if (match != null && Text(match,"game_id") != Text(candidate,"game_id")) return null;
                    match = candidate;
                }
            }
            return match;
        }

        static Row Register(string root, string key, Row binding)
        {
            var sidecar = Path.Combine(root,"history",key+".json");
            using (Lock(root)) {
                var prior = Read(sidecar);
                if (prior == null) {
                    Write(sidecar,binding);
                    return binding;
                }
                // Never overwrite a live producer's prior association or a
                // competing identity from another process.
                if (Object.Equals(Get(prior,"conflict"),false) && Get(prior,"game_id") == null &&
                    Key(prior.Obj("tuple")) == key && Key(binding.Obj("tuple")) == key) {
                    Write(sidecar,binding);
                    return binding;
                }
                return prior;
            }
        }

        sealed class Candidate
        {
            internal string Api, Route, Field, Layout, Method, Value;
            internal long Format;
            internal object[] Words;
            internal Row Reading, Match;
            internal string Identity { get { return Compact(new object[] {Api,Route,Field,Format,Layout,Method,Value,Words}); } }
        }

        static int OrderWords(Candidate lhs, Candidate rhs)
        {
            for (int i=0; i<Math.Min(lhs.Words.Length,rhs.Words.Length); ++i) {
                int compare = Convert.ToInt64(lhs.Words[i]).CompareTo(Convert.ToInt64(rhs.Words[i]));
                if (compare != 0) return compare;
            }
            return lhs.Words.Length.CompareTo(rhs.Words.Length);
        }

        static Candidate Restore(Row raw, string gameId, object build)
        {
            var c = new Candidate { Api=Text(raw,"api"), Route=Text(raw,"route"), Field=Text(raw,"field"),
                Layout=Text(raw,"layout"), Method=Text(raw,"method"), Value=Text(raw,"value"),
                Words=NnmDatabase.ArrayOf(raw,"words") };
            if (!NnmDatabase.Apis.Contains(c.Api) || !NnmDatabase.Routes.Contains(c.Route) || !Fields.Contains(c.Field)
                || !Hex(c.Layout,16) || c.Layout.All(ch=>ch=='0') || !Regex.IsMatch(c.Method,@"\A[a-z0-9._-]{1,47}\z")
                || c.Value.Length==0 || c.Value.Length>159 || c.Value.Any(ch=>ch<32||ch>126)
                || !UInt(Get(raw,"format")) || c.Words.Length>16 || !c.Words.All(UInt)) return null;
            c.Format=Convert.ToInt64(raw["format"]);
            var proof=raw.Obj("confidence");
            if (Text(proof,"layout")!=c.Layout || !proof.ContainsKey("last_verified_at")) return null;
            // Reproduce Catalog::Local::Apply, not the editable confidence.
            var evidence=new List<string>();
            int proofs=0, conflicts=0;
            foreach (var value in NnmDatabase.ArrayOf(proof,"evidence_ids")) {
                var item=value as string;
                if(item==null) return null;
                if (item=="located") {
                    if(evidence.Count==0) evidence.Add(item);
                    continue;
                }
                if(item==null || !Regex.IsMatch(item,@"\A(?:proof-|conflict-)[0-9a-fA-F]{16}\z")
                    || item.Substring(item.IndexOf('-')+1).All(ch=>ch=='0') || evidence.Contains(item)) continue;
                bool confirmed=item.StartsWith("proof-",StringComparison.Ordinal);
                var session=item.Substring(item.IndexOf('-')+1);
                if(confirmed) {
                    if(conflicts!=0 && evidence.Contains("conflict-"+session)) continue;
                    ++proofs;
                } else {
                    evidence.Remove("proof-"+session);
                    proofs=0;
                    ++conflicts;
                }
                evidence.Add(item);
            }
            var events=Get(raw,"calibrations") as Row;
            var calibrations=new List<object>();
            foreach(var privateId in evidence) {
                if(privateId=="located") continue;
                string id=Text(events,privateId);
                if(!Hex(id,32)) continue;
                string outcome=privateId.StartsWith("proof-",StringComparison.Ordinal)?"proof":"conflict";
                var payload=new object[] {"nr-calibration-v1",id,outcome,gameId,build,
                    c.Api,c.Route,c.Layout,c.Field,c.Method,c.Format,c.Value,c.Words};
                calibrations.Add(Obj("event_id",id,"digest",Hash(Compact(payload)),"field",c.Field,"outcome",outcome));
            }
            if(proofs==0 && (evidence.Count==0 || !Hex(Text(events,evidence.Last()),32))) return null;
            c.Reading=Obj("field",c.Field,"method",c.Method,"format",c.Format,"value",c.Value,"words",c.Words);
            c.Match=Obj();
            if(calibrations.Count>0) c.Match["calibrations"]=calibrations.ToArray();
            return c;
        }

        static bool Project(string root, Row raw, Row binding)
        {
            var tuple=binding.Obj("tuple");
            string game=Text(binding,"game_id"), buildText=Text(tuple,"exe_version");
            object build=buildText.Length==0?null:(object)buildText;
            if(raw.ContainsKey("producer_build") && !Object.Equals(raw["producer_build"],build)) return false;
            var seen=new HashSet<string>(StringComparer.Ordinal);
            var records=new List<Candidate>();
            foreach(var value in NnmDatabase.ArrayOf(raw,"records")) {
                try {
                    var record=Restore((Row)value,game,build);
                    if(record!=null && seen.Add(record.Identity)) records.Add(record);
                } catch (Exception) {}
            }
            var sorted=records.OrderBy(c=>Array.IndexOf(NnmDatabase.Apis,c.Api))
                .ThenBy(c=>Array.IndexOf(NnmDatabase.Routes,c.Route))
                .ThenBy(c=>Array.IndexOf(Fields,c.Field)).ThenBy(c=>c.Format)
                .ThenBy(c=>c.Layout,StringComparer.Ordinal).ThenBy(c=>c.Method,StringComparer.Ordinal)
                .ThenBy(c=>c.Value,StringComparer.Ordinal).ThenBy(c=>c,Comparer<Candidate>.Create(OrderWords));
            foreach(var scope in sorted.GroupBy(c=>new {c.Api,c.Route})) {
                var rules=new List<object>();
                foreach(var c in scope) {
                    string id="suggested-"+Hash(game+"|"+buildText+"|"+c.Api+"|"+c.Route+"|"+c.Layout+Compact(c.Reading)).Substring(0,32);
                    c.Reading["confidence"]=Obj("score",0,"state","learning","source","community",
                        "evidence_ids",new object[0],"verified_sessions",0,"layout",c.Layout,
                        "last_verified_at",null,"contradictions",0);
                    var engine=Text(binding,"engine");
                    rules.Add(Obj("rule_id",id,"revision",1,"game_id",game,"game_build",build,
                        "engine",engine.Length==0?"unknown":engine,"api",c.Api,"route",c.Route,
                        "layout",c.Layout,"match",c.Match,"fields",new object[]{c.Reading},
                        "settings",new object[0],"sources",new object[0],"history",new object[0]));
                }
                var identity=new Dictionary<string,object>(binding.Obj("identity"));
                identity["source_api"]=scope.Key.Api;
                identity["source_route"]=scope.Key.Route;
                var unknown=Obj("status","unknown","motion",null,"depth",null);
                var report=Obj("game_id",game,"game_build",build,"nexus_build",null,
                    "api",scope.Key.Api,"route",scope.Key.Route,"hdr",null,
                    "hardware",Obj("gpu",null,"driver",null),"settings",Obj(),
                    "resolution",Obj("render",null,"output",null),"results",Obj("nr",unknown,"sr",unknown,"fg",unknown),
                    "metrics",Obj(),"source","community","evidence_ids",new object[0]);
                var logical=Obj("report",report,"identity",identity,"observations",new object[0],"rules",rules.ToArray());
                if(!new NnmCommunity(root,true).PersistHistorical(logical)) return false;
            }
            return true;
        }

        internal static void Synchronize(string root, NnmDatabase catalog)
        {
            int unassociated=0, invalid=0;
            try {
                if(!Path.IsPathRooted(root)) return;
                string learned=Path.Combine(Path.GetDirectoryName(root),"Learned");
                if(Directory.Exists(learned)) {
                    foreach(var file in Directory.EnumerateFiles(learned,"*.json",SearchOption.TopDirectoryOnly)) {
                        string key=Path.GetFileNameWithoutExtension(file);
                        if(!Hex(key,64)) continue;
                        try {
                            var binding=Read(Path.Combine(root,"history",key+".json"));
                            var raw=Read(file,true);
                            if(binding==null || (Get(binding,"game_id")==null && Object.Equals(Get(binding,"conflict"),false))) {
                                var inferred=Infer(key,raw,catalog);
                                if(inferred!=null) binding=Register(root,key,inferred);
                            }
                            if(!Exact(binding,key)) { ++unassociated; continue; }
                            var tuple=binding.Obj("tuple");
                            object build=Text(tuple,"exe_version").Length==0?null:(object)Text(tuple,"exe_version");
                            if(raw==null || raw.ContainsKey("producer_build")&&!Object.Equals(raw["producer_build"],build)) {
                                ++unassociated; continue;
                            }
                            if(!Project(root,raw,binding)) ++invalid;
                        } catch(Exception) { ++invalid; }
                    }
                }
                using(Lock(root)) {
                    var state=Obj("schema",1,"unassociated",unassociated,"invalid",invalid);
                    var path=Path.Combine(root,"history-pending.json");
                    if(Compact(state)!=Compact(Read(path))) Write(path,state);
                }
            } catch(Exception) {}
        }
    }
}
