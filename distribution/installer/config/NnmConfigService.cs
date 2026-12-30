// SPDX-License-Identifier: MIT
using System;
using System.Collections.Generic;
using System.Linq;
using System.IO;
using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using System.Security.Cryptography;
using System.Web.Script.Serialization;

namespace NexusSetup
{
    public sealed class NnmConfigField
    {
        public string Key, Label, Group, Kind, Owner, Value, Default, Availability, Scope;
        public int Stage;
        internal bool SlotArchive, SlotManaged, SharedMotion, InheritMissing, Explicit;
        public double? Minimum, Maximum;
        public double? MinimumNonzero;
        public List<double> Allowed = new List<double>();
        public Dictionary<string,string> Choices = new Dictionary<string,string>();
        public string BindingKind; public int MinimumButtons;
        public bool PresetShareable=true, AllowAbsent;
        internal string VersionKey; internal int VersionValue;
        public Dictionary<int,string[]> ControllerButtons = new Dictionary<int,string[]>();
    }
    public sealed class NnmConfigPreset
    {
        public string Id, Label, Kind, RecommendedMode;
        public bool Available;
    }
    public sealed class NnmConfigConflict
    {
        public string Key, Baseline, Current, Proposed;
    }
    public sealed class NnmConfigResult
    {
        public string Status, Reason;
        public List<NnmConfigConflict> Conflicts = new List<NnmConfigConflict>();
    }
    public sealed class NnmConfigDocument
    {
        public string GameExe, Version, NativeIni, SourceIni, CarrierIni, Reason, PipelineStatus;
        public bool IsDraft, Running, RecoveryRequired;
        public List<NnmConfigField> Fields = new List<NnmConfigField>();
        public List<NnmConfigPreset> Presets = new List<NnmConfigPreset>();
        internal IDictionary<string,object> Contract;
        internal Dictionary<string,string> Baseline = new Dictionary<string,string>(StringComparer.Ordinal);
        internal string RequestedPreset;
        internal Dictionary<string,object> ImportedUnknown = new Dictionary<string,object>();
        internal string ProfileId, ProfilePath, ProfileOwner;
        internal IDictionary<string,object> Profile;
        internal string ProfileHash;
        internal bool ProfileConflict;
        internal bool SingleProfiles, UnifiedScene, LegacyEstimation, LegacyDlaa;
    }

    // Models ReShade's key-value INI, preserving bytes outside the edited lines.
    // Duplicate keys are not silently interpreted as a single value.
    internal sealed class NnmIni
    {
        internal string Path, Hash, Text, Newline;
        internal Encoding Encoding;
        internal byte[] Preamble;
        private string[] lines;
        internal bool Exists;
        internal NnmIni(string path)
        {
            Path=path; Exists=File.Exists(path);
            var bytes=Exists?File.ReadAllBytes(path):new byte[0];
            Hash=Exists?NnmConfigService.Hash(bytes):null;
            Preamble=new byte[0]; Encoding=new UTF8Encoding(false,true);
            if(bytes.Length>=3 && bytes[0]==239 && bytes[1]==187 && bytes[2]==191) Preamble=new byte[]{239,187,191};
            else if(bytes.Length>=2 && bytes[0]==255 && bytes[1]==254) {Preamble=new byte[]{255,254};Encoding=new UnicodeEncoding(false,false,true);}
            else if(bytes.Length>=2 && bytes[0]==254 && bytes[1]==255) {Preamble=new byte[]{254,255};Encoding=new UnicodeEncoding(true,false,true);}
            try { Text=Encoding.GetString(bytes,Preamble.Length,bytes.Length-Preamble.Length); }
            catch(DecoderFallbackException) {
                if(Preamble.Length!=0)throw;
                Encoding=Encoding.GetEncoding(Encoding.Default.CodePage,EncoderFallback.ExceptionFallback,DecoderFallback.ExceptionFallback);
                Text=Encoding.GetString(bytes);
            }
            if(Text.IndexOf('\0')>=0) throw new InvalidDataException("Unsupported INI encoding or binary configuration.");
            Newline=Text.Contains("\r\n")?"\r\n":Text.Contains("\n")?"\n":Text.Contains("\r")?"\r":Environment.NewLine;
            lines=Regex.Split(Text,"(?<=\\n)|(?<=\\r)(?!\\n)"); // retains existing per-line delimiters
        }
        static string Section(string line)
        {
            var m=Regex.Match(line,@"^\s*\[([^\]]+)\]\s*(?:[;#].*)?$");
            return m.Success?m.Groups[1].Value.Trim():null;
        }
        static Match KeyLine(string line)
        {
            return Regex.Match(line,@"^([ \t]*)([^=;\#\[\r\n]+?)([ \t]*=[ \t]*)([^\r\n]*)(\r\n|\r|\n|$)");
        }
        internal bool HasSettings(string section)
        {
            string active="";
            foreach(var line in lines){
                var name=Section(line);if(name!=null){active=name;continue;}
                if(String.Equals(active,section,StringComparison.OrdinalIgnoreCase)&&KeyLine(line).Success)return true;
            }
            return false;
        }
        internal string Read(string section,string key)
        {
            int ignored; return Locate(section,key,out ignored);
        }
        private string Locate(string section,string key,out int index)
        {
            index=-1; string active="",value=null;
            for(int i=0;i<lines.Length;i++)
            {
                string name=Section(lines[i]);if(name!=null){active=name;continue;}
                if(!String.Equals(active,section,StringComparison.OrdinalIgnoreCase))continue;
                var m=KeyLine(lines[i]);
                if(!m.Success||!String.Equals(m.Groups[2].Value.Trim(),key,StringComparison.OrdinalIgnoreCase))continue;
                if(index>=0)throw new InvalidDataException("Duplicate INI setting: "+key);
                index=i;value=m.Groups[4].Value.Trim();
            }
            return value;
        }
        internal void Edit(string section,string key,string value)
        {
            if(value!=null && (value.IndexOfAny(new[]{'\r','\n','\0'})>=0))throw new InvalidDataException("Invalid configuration value.");
            int index; string previous=Locate(section,key,out index);
            if(previous==value)return;
            if(index>=0)
            {
                if(value==null)lines[index]="";
                else { var m=KeyLine(lines[index]);lines[index]=m.Groups[1].Value+m.Groups[2].Value+m.Groups[3].Value+value+m.Groups[5].Value; }
                return;
            }
            if(value==null)return;
            int begin=-1,end=lines.Length;
            for(int i=0;i<lines.Length;i++)
            {
                var s=Section(lines[i]);
                if(s==null)continue;
                if(begin>=0){end=i;break;}
                if(String.Equals(s,section,StringComparison.OrdinalIgnoreCase))begin=i;
            }
            var list=lines.ToList();
            if(begin<0)
            {
                string all=String.Concat(lines);

                if(all.Length>0&&!all.EndsWith("\n")&&!all.EndsWith("\r"))list.Add(Newline);
                // Keep each inserted line separately addressable by Locate.
                // A multi-line element hides its section from later edits.
                list.Add("["+section+"]"+Newline);
                list.Add(key+"="+value+Newline);
            }
            else
            {
                if(end>0 && list[end-1].Length>0&&!list[end-1].EndsWith("\n")&&!list[end-1].EndsWith("\r"))list[end-1]+=Newline;
                list.Insert(end,key+"="+value+Newline);
            }
            lines=list.ToArray();
        }
        internal byte[] Bytes()
        {
            return Preamble.Concat(Encoding.GetBytes(String.Concat(lines))).ToArray();
        }
    }

    public sealed class NnmConfigService
    {
        const string RuntimeSection="RenoDX.DLSS5", BridgeSection="NR-Nexus-Bridge";
        static readonly CultureInfo Inv=CultureInfo.InvariantCulture;
        readonly string stateRoot, profileRoot;
        public NnmConfigService(string stateRoot):this(stateRoot,System.IO.Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"NR Nexus","Profiles")){}
        public NnmConfigService(string stateRoot,string profileRoot){this.stateRoot=Path.GetFullPath(stateRoot);this.profileRoot=Path.GetFullPath(profileRoot);}
        internal static string Hash(byte[] bytes){using(var sha=SHA256.Create())return BitConverter.ToString(sha.ComputeHash(bytes)).Replace("-","").ToLowerInvariant();}
        static string Str(object x){return x==null?null:Convert.ToString(x,Inv);}
        internal static IDictionary<string,object> Obj(object o){return o as IDictionary<string,object>;}
        internal static object Get(IDictionary<string,object> d,string k){object o;return d!=null&&d.TryGetValue(k,out o)?o:null;}
        static JavaScriptSerializer Json(){return new JavaScriptSerializer{MaxJsonLength=4*1024*1024,RecursionLimit=32};}
        static string NormalizeVersion(string v){if(v==null)return "";v=v.Trim().TrimStart('v');if(Regex.IsMatch(v,@"^\d+\.\d+\.\d+\.0$"))v=v.Substring(0,v.Length-2);return v;}
        static string OwnerPath(NnmConfigDocument d,NnmConfigField f){return f.Owner=="source"?d.SourceIni:!String.IsNullOrEmpty(d.CarrierIni)?d.CarrierIni:d.NativeIni;}
        static string OwnerSection(NnmConfigField f){return f.Key.StartsWith("Bridge.",StringComparison.Ordinal)?BridgeSection:RuntimeSection;}
        static string OwnerKey(NnmConfigField f){return f.Key.StartsWith("Bridge.",StringComparison.Ordinal)?f.Key.Substring(7):f.Key;}
        static string ValueString(object x,string kind){if(x is bool)return (bool)x?"1":"0";return Str(x);}
        static double? Num(object o){if(o==null)return null;return Convert.ToDouble(o,Inv);}
        static string Full(string path){return String.IsNullOrWhiteSpace(path)?null:Path.GetFullPath(path);}
        static bool IsRunning(NnmConfigDocument d) {
            if(d.IsDraft)return false;
            var paths=new List<string>{d.GameExe};
            if(d.CarrierIni!=null)paths.Add(Path.Combine(Path.GetDirectoryName(d.CarrierIni),"nexus-carrier.exe"));
            foreach(var path in paths) {
                foreach(var p in System.Diagnostics.Process.GetProcessesByName(Path.GetFileNameWithoutExtension(path))) {
                    using(p) try{if(String.Equals(p.MainModule.FileName,path,StringComparison.OrdinalIgnoreCase))return true;}catch(System.ComponentModel.Win32Exception){}
                }
            }
            return false;
        }
        public static string Translate(NnmConfigDocument d,string code,string key)
        {
            if(d==null||d.Contract==null||code=="en"||key==null)return null;
            var languages=Obj(Get(d.Contract,"translations"));
            return Str(Get(Obj(Get(languages,code)),key));
        }
        public NnmConfigDocument Open(string gameExe,string addonVersion,string nativeIni,string sourceIni=null,string carrierIni=null,bool running=false)
        {
            var d=new NnmConfigDocument{GameExe=Path.GetFullPath(gameExe),Version=NormalizeVersion(addonVersion),NativeIni=Full(nativeIni),SourceIni=Full(sourceIni),CarrierIni=Full(carrierIni),Running=running,IsDraft=nativeIni==null&&carrierIni==null};
            string data=NnmGeneratedContract.Get(d.Version);
            if(data==null){d.Reason="The installed version has no verified configuration contract.";return d;}
            d.Contract=Json().DeserializeObject(data) as IDictionary<string,object>;
            var docs=new Dictionary<string,NnmIni>(StringComparer.OrdinalIgnoreCase);
            foreach(var entry in (System.Collections.IEnumerable)Get(d.Contract,"fields"))
            {
                var f=Obj(entry);
                var field=new NnmConfigField{Key=Str(Get(f,"key")),Label=Str(Get(f,"label")),Group=Str(Get(f,"group")),Kind=Str(Get(f,"kind")),Owner=Str(Get(f,"owner")),Scope=Str(Get(f,"scope")),Stage=Convert.ToInt32(Get(f,"stage"),Inv),Minimum=Num(Get(f,"min")),Maximum=Num(Get(f,"max"))};
                field.Default=ValueString(Get(f,"default"),field.Kind);
                field.SlotArchive=Object.Equals(Get(f,"slotArchive"),true);
                field.SlotManaged=Object.Equals(Get(f,"slotManaged"),true);
                field.InheritMissing=Object.Equals(Get(f,"inheritMissing"),true);
                field.SharedMotion=Object.Equals(Get(f,"sharedMotion"),true);
                field.MinimumNonzero=Num(Get(f,"minNonzero"));
                var allowed=Get(f,"allowed") as System.Collections.IEnumerable;
                if(allowed!=null)foreach(var item in allowed)field.Allowed.Add(Convert.ToDouble(item,Inv));
                var choices=Obj(Get(f,"choices"));if(choices!=null)foreach(var choice in choices)field.Choices[choice.Key]=Str(choice.Value);
                field.BindingKind=Str(Get(f,"bindingKind"));
                field.PresetShareable=!Object.Equals(Get(f,"shareable"),false);
                field.AllowAbsent=Object.Equals(Get(f,"allowAbsent"),true);
                field.VersionKey=Str(Get(f,"versionKey"));field.VersionValue=Convert.ToInt32(Get(f,"versionValue"),Inv);
                var buttons=Obj(Get(f,"controllerButtons"));
                if(buttons!=null){
                    field.MinimumButtons=Convert.ToInt32(Get(f,"minimumButtons"),Inv);
                    foreach(var button in buttons)field.ControllerButtons[Int32.Parse(button.Key,Inv)]=((System.Collections.IEnumerable)button.Value).Cast<object>().Select(Str).ToArray();
                }
                if(field.Owner=="source-or-native"&&!d.IsDraft)field.Owner=d.CarrierIni!=null||d.SourceIni!=null?"source":"runtime";
                field.Availability=field.Kind=="unknown"?"RuntimeOnly":"Available";
                if(!d.IsDraft&&field.Owner=="source"&&d.SourceIni==null)field.Availability="NotApplicable";
                var path=OwnerPath(d,field);
                if(!d.IsDraft&&path!=null)
                {
                    if(!docs.ContainsKey(path))docs[path]=new NnmIni(path);
                    var ini=docs[path];
                    int fileVersion;
                    var cfgVersion=ini.Read(RuntimeSection,"ConfigVersion");
                    var supported=Get(d.Contract,"configVersion");
                    if(cfgVersion!=null&&(!Int32.TryParse(cfgVersion,out fileVersion)||supported==null||fileVersion>Convert.ToInt32(supported,Inv)))field.Availability="FutureConfiguration";
                    var current=ini.Read(OwnerSection(field),OwnerKey(field));
                    d.Baseline[field.Key]=current;
                    field.Value=current??field.Default;
                    if(field.VersionKey!=null){
                        if(!PolicyWritable(field,ini))field.Availability="FutureConfiguration";
                        field.Value=PolicyValue(field,ini,current,Convert.ToInt32(supported,Inv));
                    }
                    field.Explicit=current!=null;
                }
                else{d.Baseline[field.Key]=null;field.Value=field.Default;}
                d.Fields.Add(field);
            }
            d.SingleProfiles=Object.Equals(Get(d.Contract,"singleProfiles"),true);
            d.UnifiedScene=d.Fields.Any(f=>f.Key=="NRSceneFeed")&&d.Fields.Any(f=>f.Key=="NRDLSSSRMode");
            if(d.UnifiedScene&&!d.IsDraft){
                var ini=docs[d.CarrierIni??d.NativeIni];
                if(d.SingleProfiles){
                    var dynamicMode=d.Fields.Single(f=>f.Key=="NRDLSSMFGDynamic");
                    if(!dynamicMode.Explicit)dynamicMode.Value=ImplicitMfgRate(d,key=>ini.Read(RuntimeSection,key))?"1":"0";
                }
                d.LegacyEstimation=ini.Read(RuntimeSection,"NRTemporalGuideEstimation")=="1";
                d.LegacyDlaa=d.LegacyEstimation&&ini.Read(RuntimeSection,"NRNativeDlaa")=="1"
                    &&d.Baseline["NRSceneFeed"]==null&&d.Baseline["NRDLSSSRMode"]==null;
                // Project the runtime upgrade for preview without writing on open.
                if(d.LegacyDlaa){
                    var projection=new Dictionary<string,string>();
                    MigrateLegacyDlaa(d,projection,true);
                    foreach(var pair in projection)d.Fields.Single(f=>f.Key==pair.Key).Value=pair.Value;
                }
            }
            d.Running=running||IsRunning(d);
            d.RecoveryRequired=File.Exists(JournalPath(d));
            if(d.RecoveryRequired)d.Reason="A configuration save was interrupted. Recover the changed configuration before editing.";
            if(d.SingleProfiles&&d.IsDraft&&!File.Exists(DraftPath(d))){
                // Show a recommendation only. Do not turn it into a pending installation request.
                var recommendation=PresetValues(d,"official_balanced");
                d.RequestedPreset=null;
                foreach(var field in d.Fields.Where(f=>recommendation.ContainsKey(f.Key)))field.Value=recommendation[field.Key];
            }
            if(d.IsDraft)ReadDraft(d);
            else ReadProfile(d,docs);
            if(Object.Equals(Get(d.Contract,"pipelineRequest"),true)) {
                var pipelineIni=d.CarrierIni??d.NativeIni;
                var request=pipelineIni!=null&&docs.ContainsKey(pipelineIni)?docs[pipelineIni].Read(RuntimeSection,"NNMPipelinePresetRequest"):null;
                var receipt=pipelineIni!=null&&docs.ContainsKey(pipelineIni)?docs[pipelineIni].Read(RuntimeSection,"NNMPipelinePresetResult"):null;
                if(request!=null&&request.Length>33)d.PipelineStatus=receipt!=null&&receipt.StartsWith(request.Substring(0,33),StringComparison.Ordinal)?receipt.Substring(33):"pending";
                if(!d.SingleProfiles)foreach(var spec in new[]{new[]{"pipeline_low_latency","Low latency"},new[]{"pipeline_balanced","Balanced"},new[]{"pipeline_smooth","Smoother motion"},new[]{"restore_sources","Restore automatic sources"}})
                    if(spec[0]!="restore_sources"||!d.UnifiedScene||(Obj(Get(d.Contract,"automaticSources"))??new Dictionary<string,object>()).Count>0)
                        d.Presets.Add(new NnmConfigPreset{Id=spec[0],Label=spec[1],Kind="pipeline",Available=true});
            }
            var presets=Obj(Get(d.Contract,"presets"));
            if(presets!=null)foreach(var id in new[]{"official_lite","official_balanced","official_max"})
                if(presets.ContainsKey(id))d.Presets.Add(new NnmConfigPreset{Id=id,Kind="quality",RecommendedMode=Str(Get(Obj(Get(d.Contract,"recommendedModes")),id)),Label=d.SingleProfiles?(id=="official_lite"?"Lite":id=="official_balanced"?"Balanced":"Max"):(id=="official_lite"?"NR Lite":id=="official_balanced"?"NR Balanced":"NR Max"),Available=true});
            for(int i=1;i<=3;i++) {
                string id="custom_slot_"+i;
                var slot=Slot(d,id);
                d.Presets.Add(new NnmConfigPreset{Id=id,Kind="quality",Label=Str(Get(slot,"name"))??"Custom "+i,Available=slot!=null&&Object.Equals(Get(slot,"populated"),true)});
            }
            return d;
        }
        string DraftPath(NnmConfigDocument d){return Path.Combine(stateRoot,"config-drafts",Hash(Encoding.Unicode.GetBytes(d.GameExe.ToLowerInvariant()))+".json");}
        string JournalPath(NnmConfigDocument d){return Path.Combine(stateRoot,"config-pending",Hash(Encoding.Unicode.GetBytes(d.GameExe.ToLowerInvariant()))+".json");}
        void ReadDraft(NnmConfigDocument d)
        {
            var path=DraftPath(d);if(!File.Exists(path))return;
            var doc=Obj(Json().DeserializeObject(File.ReadAllText(path,Encoding.UTF8)));
            if(Str(Get(doc,"version"))!=d.Version)return;
            if(Str(Get(doc,"exe"))!=d.GameExe)return;
            var changes=Obj(Get(doc,"changes"));
            if(changes==null)return;
            foreach(var field in d.Fields){object value;if(changes.TryGetValue(field.Key,out value)){field.Value=Str(value);field.Explicit=true;}}
            d.RequestedPreset=Str(Get(doc,"preset"));
        }
        static IDictionary<string,object> Slot(NnmConfigDocument d,string id){return Obj(Get(Obj(Get(d.Profile,"slots")),id));}
        void ReadProfile(NnmConfigDocument d,Dictionary<string,NnmIni> docs)
        {
            string runtime=d.CarrierIni??d.NativeIni;
            if(runtime==null||!docs.ContainsKey(runtime))return;
            var gameId=docs[runtime].Read(RuntimeSection,"ProfileGameId");
            var ownerExe=d.CarrierIni==null?d.GameExe:Path.Combine(Path.GetDirectoryName(d.CarrierIni),"nexus-carrier.exe");
            if(!File.Exists(ownerExe))return;
            d.ProfileOwner=Hash(Encoding.Unicode.GetBytes(Path.GetFullPath(ownerExe).ToLowerInvariant()));
            if(gameId==null||!Regex.IsMatch(gameId,"^[0-9a-fA-F]{32}$"))return;
            d.ProfileId=gameId.ToLowerInvariant();d.ProfilePath=Path.Combine(profileRoot,d.ProfileId,"slots.json");
            if(!File.Exists(d.ProfilePath))return;
            byte[] bytes=File.ReadAllBytes(d.ProfilePath);
            var decoded=Obj(Json().DeserializeObject(Encoding.UTF8.GetString(bytes).TrimStart('\ufeff')));
            if(d.SingleProfiles&&SlotIds.Any(id=>Convert.ToInt32(Get(Obj(Get(Obj(Get(decoded,"slots")),id)),"template_version"),Inv)>Convert.ToInt32(Get(d.Contract,"templateVersion"),Inv)))
                throw new InvalidDataException("Profile slots require a newer version.");
            if(Str(Get(decoded,"owner"))!=d.ProfileOwner||Str(Get(decoded,"format"))!="nr-nexus-profiles"||Str(Get(decoded,"schema_version"))!="1"){d.ProfileConflict=true;d.ProfilePath=null;return;}
            d.Profile=decoded;d.ProfileHash=Hash(bytes);
            if(d.SingleProfiles)foreach(var id in SlotIds.Take(3)){
                var slot=Slot(d,id);
                if(slot==null||Convert.ToInt32(Get(slot,"template_version"),Inv)>=5)continue;
                var snapshot=Obj(Get(slot,"snapshot"));var overrides=Obj(Get(slot,"overrides"));
                if(snapshot==null||overrides==null)continue;
                foreach(var field in d.Fields.Where(f=>f.SharedMotion))
                    if(snapshot.ContainsKey(field.Key)&&!overrides.ContainsKey(field.Key))overrides[field.Key]=snapshot[field.Key];
            }
            var extension=d.ProfilePath+".resource-strategy.json";
            if(File.Exists(extension)){
                var ext=Obj(Json().DeserializeObject(File.ReadAllText(extension,Encoding.UTF8)));
                var values=Get(ext,d.ProfileHash) as System.Collections.IList;
                var fields=ProfileFields(d.Profile);
                if(values!=null&&values.Count==fields.Count)for(int i=0;i<fields.Count;i++)
                    if(values[i]!=null&&fields[i]!=null)fields[i]["NRAdaptiveResourceStrategy"]=values[i];
            }
            // Pre-v5 local snapshots used the preparation mode when no strategy
            // survived the digest check. New snapshots and shared files stay sparse.
            if(d.SingleProfiles)foreach(var id in SlotIds){
                var slot=Slot(d,id);
                var version=Convert.ToInt32(Get(slot,"template_version"),Inv);
                if(version<1||version>=5)continue;
                RestoreLegacyStrategy(Obj(Get(slot,"snapshot")));
                if(Str(Get(d.Profile,"selected"))==id)RestoreLegacyStrategy(Obj(Get(d.Profile,"last_applied")));
            }
        }
        static void RestoreLegacyStrategy(IDictionary<string,object> values){
            const string key="NRAdaptiveResourceStrategy";
            if(values!=null&&values.Count!=0&&!values.ContainsKey(key))values[key]=0;
        }

        static readonly string[] SlotIds={"official_lite","official_balanced","official_max","custom_slot_1","custom_slot_2","custom_slot_3"};
        static List<IDictionary<string,object>> ProfileFields(IDictionary<string,object> profile){
            var result=new List<IDictionary<string,object>>{Obj(Get(profile,"last_applied"))};
            foreach(var id in SlotIds){var slot=Obj(Get(Obj(Get(profile,"slots")),id));result.Add(Obj(Get(slot,"snapshot")));result.Add(Obj(Get(slot,"overrides")));}
            return result;
        }
        static object TypedValue(NnmConfigField field,string raw){
            if(field.Kind=="boolean")return raw=="1"||String.Equals(raw,"true",StringComparison.OrdinalIgnoreCase);
            if(field.Kind=="integer")return Int64.Parse(raw,Inv);
            if(field.Kind=="number")return (double)(float)Double.Parse(raw,Inv);
            return raw;
        }
        void PrepareProfile(NnmConfigDocument d,Dictionary<string,NnmIni> docs,List<Tuple<string,byte[],string>> staged,Dictionary<string,string> gameChanges,out FileStream profileLock,string customId=null,string customName=null,Dictionary<string,string> customChanges=null,bool renameOnly=false,Dictionary<string,object> importedSlot=null){
            profileLock=null;var id=customId??d.RequestedPreset;if(String.IsNullOrEmpty(id)||!SlotIds.Contains(id))return;
            if(d.ProfileConflict)throw new InvalidOperationException("The saved profile belongs to another executable or was not recognized. Reload the game profile before saving.");
            string runtime=d.CarrierIni??d.NativeIni;if(runtime==null||String.IsNullOrEmpty(d.ProfileOwner))throw new InvalidOperationException("The installed runtime owner could not be verified.");
            if(!docs.ContainsKey(runtime))docs[runtime]=new NnmIni(runtime);
            var ini=docs[runtime];
            var profileId=ini.Read(RuntimeSection,"ProfileGameId");
            if(profileId!=null&&!Regex.IsMatch(profileId,"^[a-fA-F0-9]{32}$"))throw new InvalidOperationException("Invalid stored profile identity.");
            if(profileId==null)profileId=Guid.NewGuid().ToString("N");
            var path=Path.Combine(profileRoot,profileId.ToLowerInvariant(),"slots.json");
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            profileLock=new FileStream(path+".lock",FileMode.OpenOrCreate,FileAccess.ReadWrite,FileShare.None);
            var previous=File.Exists(path)?Hash(File.ReadAllBytes(path)):null;
            if(previous!=d.ProfileHash)throw new IOException("Profiles changed before saving; reopen configuration.");
            IDictionary<string,object> profile=d.Profile==null?null:Obj(Json().DeserializeObject(Json().Serialize(d.Profile)));
            if(profile==null){
                var slots=new Dictionary<string,object>();
                for(int i=0;i<SlotIds.Length;i++)slots[SlotIds[i]]=new Dictionary<string,object>{{"name",""},{"populated",i<3},{"template_version",Get(d.Contract,"templateVersion")},{"snapshot",new Dictionary<string,object>()},{"overrides",new Dictionary<string,object>()}};
                profile=new Dictionary<string,object>{{"format","nr-nexus-profiles"},{"schema_version",1},{"revision",0},{"owner",d.ProfileOwner},{"selected",""},{"last_applied",new Dictionary<string,object>()},{"slots",slots}};
            }
            if(ArchivesGuides(d))foreach(var fields in ProfileFields(profile)){
                object value;
                if(fields==null)continue;
                if(fields.TryGetValue(GuideKey,out value))ValidateArchivedGuide(value);
                if(!d.UnifiedScene)continue;
                if(fields.TryGetValue("NRNativeDlaa",out value)&&(!(value is int)||(int)value<0||(int)value>1))
                    throw new InvalidDataException("Invalid legacy value: NRNativeDlaa");
                foreach(var field in d.Fields.Where(f=>f.SlotArchive)){
                    if(!fields.TryGetValue(field.Key,out value))continue;
                    if(!(value is int)&&!(field.Kind=="number"&&(value is decimal||value is double||value is long)))
                        throw new InvalidDataException("Invalid Slot value: "+field.Key);
                    Validate(field,Str(value));
                }
            }
            var slot=Obj(Get(Obj(Get(profile,"slots")),id));
            if(slot==null||((customId==null||renameOnly)&&!Object.Equals(Get(slot,"populated"),true)))throw new InvalidOperationException("The requested slot is no longer available.");
            var snapshot=importedSlot??new Dictionary<string,object>();
            var recipes=Obj(Get(d.Contract,"presets"));var template=Obj(Get(recipes,"official_balanced"));
            if(!renameOnly&&importedSlot==null)foreach(var f in d.Fields.Where(x=>d.SingleProfiles?x.SlotManaged:PictureField(x)||x.Key=="NRPresentGuides"&&template!=null&&template.ContainsKey(x.Key))) {
                if(f.Availability!="Available"||f.Default==null)throw new InvalidOperationException("The selected profile requires an unresolved setting: "+f.Key);
                string raw;
                if(customChanges==null||!customChanges.TryGetValue(f.Key,out raw)){
                    // This selection and the explicit edits are one transaction.
                    // Exact staged values own the profile comparison snapshot.
                    if(customId!=null||!gameChanges.TryGetValue(f.Key,out raw))raw=ini.Read(RuntimeSection,f.Key);
                    if(d.SingleProfiles&&raw==null){
                        if(customId!=null&&f.InheritMissing)continue;
                        if(f.Key=="NRDLSSMFGDynamic")raw=ImplicitMfgRate(d,key=>ini.Read(RuntimeSection,key))?"1":"0";
                    }
                    if(d.SingleProfiles&&customId!=null&&d.LegacyDlaa&&(IsSceneControl(f.Key)||f.Key==UnifiedRatio))raw=f.Value;
                    raw=raw??(d.SingleProfiles?f.Value:f.Default);
                }
                snapshot[f.Key]=TypedValue(f,Validate(f,raw));
            }
            if(customId==null){profile["selected"]=id;profile["last_applied"]=snapshot;}
            else {
                slot["name"]=customName;
                // Match profile_ui::Assign: replacing the selected slot without
                // applying it leaves the game settings intact and clears selection.
                if(!renameOnly&&Str(Get(profile,"selected"))==id)profile["selected"]="";
            }
            profile["revision"]=checked(Convert.ToInt64(Get(profile,"revision"),Inv)+1);
            // Selecting a sparse Custom slot never turns inherited settings into overrides.
            if(!renameOnly&&!(d.SingleProfiles&&customId==null&&id.StartsWith("custom_slot_",StringComparison.Ordinal))){
                // Keep the Slot's own metadata separate from last_applied and the game INI.
                var stored=new Dictionary<string,object>(snapshot);
                // last_applied is dense for comparison with the live snapshot.
                // The official Slot stores its request, including any explicit overrides.
                if(d.SingleProfiles&&customId==null){
                    var savedOverrides=Obj(Get(slot,"overrides"));
                    if(savedOverrides==null)throw new InvalidDataException("Invalid official profile overrides.");
                    var recipe=OfficialRecipe(d,id);
                    // Only the staged settings can be edits. A dense live snapshot also
                    // contains dormant ratios and the machine's current FG preferences.
                    foreach(var field in d.Fields.Where(x=>x.SlotManaged&&gameChanges.ContainsKey(x.Key))){
                        object previousOverride;string shipped;
                        var value=snapshot[field.Key];
                        if(savedOverrides.TryGetValue(field.Key,out previousOverride)
                           &&Object.Equals(value,TypedValue(field,Validate(field,ValueString(previousOverride,field.Kind)))))continue;
                        if(recipe.TryGetValue(field.Key,out shipped)&&Object.Equals(value,TypedValue(field,Validate(field,shipped))))
                            savedOverrides.Remove(field.Key);
                        else savedOverrides[field.Key]=value;
                    }
                    foreach(var field in d.Fields.Where(x=>x.InheritMissing||x.Key.StartsWith("NRDLSSSRRatio",StringComparison.Ordinal)))
                        if(!savedOverrides.ContainsKey(field.Key))stored.Remove(field.Key);
                }
                if(importedSlot!=null)slot["overrides"]=new Dictionary<string,object>();
                if(importedSlot==null&&ArchivesGuides(d)){
                    var prior=Obj(Get(slot,"snapshot"));
                    var overrides=Obj(Get(slot,"overrides"));
                    IEnumerable<string> keys=new[]{GuideKey};
                    if(d.UnifiedScene)keys=keys.Concat(new[]{"NRNativeDlaa"}).Concat(d.Fields.Where(f=>f.SlotArchive).Select(f=>f.Key));
                    foreach(var key in keys){
                        object archived;
                        if((id.StartsWith("official_",StringComparison.Ordinal)&&overrides!=null&&overrides.TryGetValue(key,out archived))
                           ||(prior!=null&&prior.TryGetValue(key,out archived)))stored[key]=archived;
                    }
                }
                slot["snapshot"]=stored;slot["template_version"]=Get(d.Contract,"templateVersion");slot["populated"]=true;
            }
            // Previous Manager previews inferred the three pass mask follow
            // members from numeric fallback literals. Normalize only that
            // known legacy representation before writing the current profile.
            foreach(var fields in ProfileFields(profile))if(fields!=null)for(int pass=2;pass<=4;pass++){
                var key="NRPass"+pass+"ControlMaskFollowPass1";
                object value;
                var contractField=d.Fields.FirstOrDefault(f=>f.Key==key&&f.Kind=="boolean");
                if(contractField!=null&&fields.TryGetValue(key,out value)&&!(value is bool)){
                    var raw=Str(value);
                    if(raw=="0"||raw=="1")fields[key]=raw=="1";
                }
            }
            // Keep the digest-bound resource-strategy extension exactly as the runtime does.
            var strategies=new List<object>();bool any=false;
            foreach(var f in ProfileFields(profile)){object value=null;if(f!=null&&f.TryGetValue("NRAdaptiveResourceStrategy",out value)){f.Remove("NRAdaptiveResourceStrategy");any=true;}strategies.Add(value);}
            var bytes=new UTF8Encoding(false).GetBytes(Json().Serialize(profile)+"\r\n");
            if(any){var extPath=path+".resource-strategy.json";var old=File.Exists(extPath)?File.ReadAllBytes(extPath):null;
                var ext=old==null?new Dictionary<string,object>():Obj(Json().DeserializeObject(Encoding.UTF8.GetString(old)));
                if(ext==null)throw new InvalidDataException("Invalid profile resource-strategy extension.");
                ext[Hash(bytes)]=strategies;staged.Add(Tuple.Create(extPath,new UTF8Encoding(false).GetBytes(Json().Serialize(ext)+"\n"),old==null?null:Hash(old)));
            }
            staged.Add(Tuple.Create(path,bytes,previous));
            ini.Edit(RuntimeSection,"ProfileGameId",profileId);ini.Edit(RuntimeSection,"ProfileBalancedInitialized","1");
        }

        // Reset and comparison use the shipped recipe. Selection also applies the player's overrides.
        static Dictionary<string,string> OfficialRecipe(NnmConfigDocument d,string id)
        {
            var values=Obj(Get(Obj(Get(d.Contract,"presets")),id));
            var result=new Dictionary<string,string>(StringComparer.Ordinal);
            if(values==null)throw new InvalidOperationException("Unsupported preset in this version.");
            foreach(var f in d.Fields.Where(x=>(d.SingleProfiles?x.SharedMotion||(PictureField(x)&&x.SlotManaged):PictureField(x)||x.Key=="NRPresentGuides"&&values.ContainsKey(x.Key))&&x.Availability=="Available"&&x.Default!=null))
                result[f.Key]=f.Default;
            foreach(var pair in values){var f=d.Fields.FirstOrDefault(x=>x.Key==pair.Key);if(f!=null&&f.Availability=="Available")result[f.Key]=ValueString(pair.Value,f.Kind);}
            return result;
        }
        public Dictionary<string,string> PresetValues(NnmConfigDocument d,string id)
        {
            if(d.SingleProfiles&&!SlotIds.Contains(id))throw new InvalidOperationException("Unsupported preset in this version.");
            if(id.StartsWith("pipeline_",StringComparison.Ordinal)){
                if(!Object.Equals(Get(d.Contract,"pipelineRequest"),true))throw new InvalidOperationException("This installed version does not support offline pipeline requests.");
                var goal=id.Substring(9);if(!new[]{"low_latency","balanced","smooth"}.Contains(goal))throw new InvalidOperationException("Unknown pipeline goal.");
                return new Dictionary<string,string>{{"NNMPipelinePresetRequest",Guid.NewGuid().ToString("N")+":"+goal}};
            }
            if(id=="restore_sources"){
                var sources=Obj(Get(d.Contract,"automaticSources"));if(sources==null)throw new InvalidOperationException("Automatic source settings are unavailable in this release.");
                return sources.ToDictionary(x=>x.Key,x=>ValueString(x.Value,d.Fields.First(f=>f.Key==x.Key).Kind));
            }
            var presets=Obj(Get(d.Contract,"presets"));
            var values=Obj(Get(presets,id));
            var result=new Dictionary<string,string>(StringComparer.Ordinal);
            if(id.StartsWith("official_",StringComparison.Ordinal))
            {
                result=OfficialRecipe(d,id);
                var slot=Slot(d,id);var overrides=Obj(Get(slot,"overrides"));if(overrides!=null)foreach(var pair in overrides){var f=d.Fields.FirstOrDefault(x=>x.Key==pair.Key&&x.Availability=="Available");if(f!=null)result[f.Key]=ValueString(pair.Value,f.Kind);}
            }
            else if(id.StartsWith("custom_slot_",StringComparison.Ordinal))
            {
                var slot=Slot(d,id);var snapshot=Obj(Get(slot,"snapshot"));
                if(snapshot==null||!Object.Equals(Get(slot,"populated"),true))throw new InvalidOperationException("Profile slot is empty.");
                foreach(var pair in snapshot){var f=d.Fields.FirstOrDefault(x=>x.Key==pair.Key&&x.Availability=="Available");if(f!=null)result[f.Key]=ValueString(pair.Value,f.Kind);}
            }
            else if(values!=null){foreach(var pair in values){var f=d.Fields.FirstOrDefault(x=>x.Key==pair.Key&&x.Availability=="Available");if(f!=null)result[f.Key]=ValueString(pair.Value,f.Kind);}}
            else throw new InvalidOperationException("Unsupported preset in this version.");
            if(d.UnifiedScene&&SlotIds.Contains(id)){
                // Old snapshots and official overrides also contain game-level settings.
                foreach(var field in d.Fields.Where(f=>d.SingleProfiles?!f.SlotManaged:!PictureField(f)))result.Remove(field.Key);
            }else if(ArchivesGuides(d))result.Remove(GuideKey);
            d.RequestedPreset=id;
            return result;
        }
        public Dictionary<string,string> ResetValues(NnmConfigDocument d,string scope)
        {
            if(scope=="quality"||scope=="quality-multipass"){
                if(!d.SingleProfiles)return PresetValues(d,"official_balanced");
                var balanced=OfficialRecipe(d,"official_balanced");
                return d.Fields.Where(f=>f.SlotManaged&&balanced.ContainsKey(f.Key)&&(f.Scope=="quality"||scope=="quality-multipass"&&f.Scope=="multipass"))
                    .ToDictionary(f=>f.Key,f=>balanced[f.Key],StringComparer.Ordinal);
            }
            return d.Fields.Where(f=>f.Availability=="Available"&&f.Default!=null&&(scope=="full"||f.Scope==scope)).ToDictionary(f=>f.Key,f=>f.Default,StringComparer.Ordinal);
        }
        // Mirror the runtime's per-policy version ownership. Old or absent
        // versions remain writable for SDR/HDR; the restore-scope pair is stricter.
        static bool PolicyWritable(NnmConfigField f,NnmIni ini)
        {
            var raw=ini.Read(RuntimeSection,f.VersionKey);uint version;
            if(raw!=null&&(!UInt32.TryParse(raw,NumberStyles.None,Inv,out version)||version>f.VersionValue
                    ||f.Key=="NRPresentRestoreScope"&&version!=f.VersionValue))return false;
            if(f.Key=="NRPresentRestoreScope"){
                uint scope;var current=ini.Read(RuntimeSection,f.Key);
                if(current!=null&&UInt32.TryParse(current,NumberStyles.None,Inv,out scope)&&scope>1)return false;
            }
            return true;
        }
        static string PolicyValue(NnmConfigField f,NnmIni ini,string current,int configVersion)
        {
            var version=ini.Read(RuntimeSection,f.VersionKey);
            uint value;
            if(f.Key=="NRPresentRestoreScope"){
                if(current==null&&version==null&&!ini.HasSettings(RuntimeSection))return f.Default;
                if(!PolicyWritable(f,ini)||version==null||current==null||!UInt32.TryParse(current,NumberStyles.None,Inv,out value)||value>1)return null;
                return value.ToString(Inv);
            }
            if(!PolicyWritable(f,ini))return "0";
            if(current!=null)return UInt32.TryParse(current,NumberStyles.None,Inv,out value)&&value<=f.Maximum?value.ToString(Inv):"0";
            if(f.Key=="NRPresentSdrRestorePolicy"&&ini.Read(RuntimeSection,"NRSdrBlackRestore")!=null
                 &&ini.Read(RuntimeSection,"ConfigVersion")!=configVersion.ToString(Inv))return "0";
            return f.Default;
        }
        static string Validate(NnmConfigField f,string raw)
        {
            if(f.Availability!="Available")throw new InvalidOperationException("Unavailable field: "+f.Key);
            if(f.AllowAbsent&&String.IsNullOrEmpty(raw))return null;
            if(raw==null)throw new InvalidDataException("Missing value: "+f.Key);
            raw=raw.Trim();
            if(f.Kind=="string"&&f.Choices.Count>0&&!f.Choices.ContainsKey(raw))throw new InvalidDataException("Unsupported choice: "+f.Key);
            if(f.Kind=="boolean"){
                if(String.Equals(raw,"true",StringComparison.OrdinalIgnoreCase))raw="1";
                if(String.Equals(raw,"false",StringComparison.OrdinalIgnoreCase))raw="0";
                if(raw!="0"&&raw!="1")throw new InvalidDataException("Expected a boolean: "+f.Key);
                return raw;
            }
            if(f.Kind=="string"){
                if(f.Key=="NNMPipelinePresetRequest"&&raw.Length!=0&&!Regex.IsMatch(raw,"^[a-f0-9]{32}:(low_latency|balanced|smooth)$"))throw new InvalidDataException("Invalid pipeline preset request.");
                if(raw.IndexOfAny(new[]{'\r','\n','\0'})>=0||raw.Length>256)throw new InvalidDataException("Invalid text: "+f.Key);return raw;
            }
            double value;
            if(!Double.TryParse(raw,NumberStyles.Float,Inv,out value)||Double.IsNaN(value)||Double.IsInfinity(value)||(f.Minimum.HasValue&&value<f.Minimum)||(f.Maximum.HasValue&&value>f.Maximum)||(f.Kind=="integer"&&Math.Floor(value)!=value))throw new InvalidDataException("Invalid range or type: "+f.Key);
            if(f.MinimumNonzero.HasValue&&value!=0&&value<f.MinimumNonzero)throw new InvalidDataException("Invalid nonzero range: "+f.Key);
            if(f.Allowed.Count>0&&!f.Allowed.Contains(value))throw new InvalidDataException("Unsupported value: "+f.Key);
            if(f.BindingKind=="controller"){
                if(!IsControllerChordValid(f,(int)value))throw new InvalidDataException("Invalid controller button combination: "+f.Key);
            }else if(f.Group=="Hotkeys"&&value!=0){
                var binding=(int)value;var vk=binding&255;var modifiers=binding&~255;
                bool modifier=vk==0x10||vk==0x11||vk==0x12||vk==0x5b||vk==0x5c||(vk>=0xa0&&vk<=0xa5);
                if(!((vk>=8&&vk<=254&&!modifier&&(modifiers&~0x700)==0)||(modifier&&modifiers==0)))throw new InvalidDataException("Invalid key binding: "+f.Key);
            }
            if(f.Key=="NRHdrPeakNits"&&value!=0&&(value<400||value>4000))throw new InvalidDataException("Peak brightness must be automatic or 400–4000 nits.");
            return f.Kind=="integer"?value.ToString("0",Inv):value.ToString("G",Inv);
        }
        public static bool IsControllerChordValid(NnmConfigField field,int buttons)
        {
            if(field==null||field.BindingKind!="controller")return false;
            var mask=field.ControllerButtons.Keys.Aggregate(0,(m,b)=>m|b);
            if(buttons==0)return true;
            if(buttons<0||(buttons&~mask)!=0)return false;
            return field.ControllerButtons.Keys.Count(b=>(buttons&b)!=0)>=field.MinimumButtons;
        }
        static bool Equal(string a,string b)
        {
            if(a==b)return true;if(a==null||b==null)return false;
            double av,bv;return Double.TryParse(a,NumberStyles.Float,Inv,out av)&&Double.TryParse(b,NumberStyles.Float,Inv,out bv)&&av==bv;
        }
        public NnmConfigResult Save(NnmConfigDocument d,IDictionary<string,string> changes,bool preferEdits=false)
        {
            try {
                if(File.Exists(JournalPath(d)))return new NnmConfigResult{Status="RecoveryRequired",Reason="Recover the interrupted configuration save first."};
                var validated=new Dictionary<string,string>(StringComparer.Ordinal);
                foreach(var pair in changes){var f=d.Fields.FirstOrDefault(x=>x.Key==pair.Key);if(f==null)throw new InvalidDataException("Unknown configuration field: "+pair.Key); validated[pair.Key]=Validate(f,pair.Value);}
                // Persist the preview only when a player edits the affected controls.
                // These are ordinary changes, including baseline conflict checks.
                if(d.LegacyDlaa&&validated.Keys.Any(k=>IsSceneControl(k)||k==UnifiedRatio||k==GlobalRatio||k==NativeRatio)){
                    foreach(var key in new[]{"NRUnifiedDLSSSR","NRDLSSSRMode",UnifiedRatio}){
                        if(validated.ContainsKey(key))continue;
                        var field=d.Fields.Single(f=>f.Key==key);
                        if(key!=UnifiedRatio||Equal(d.Baseline[key],"1")&&field.Value=="0")
                            validated[key]=Validate(field,field.Value);
                    }
                }
                if(d.IsDraft||d.Running||IsRunning(d))
                {
                    string path=DraftPath(d);
                    var staged=new Dictionary<string,object>();var baseline=new Dictionary<string,object>();
                    if(File.Exists(path)) {
                        var prior=Obj(Json().DeserializeObject(File.ReadAllText(path,Encoding.UTF8)));
                        if(Str(Get(prior,"version"))!=d.Version||Str(Get(prior,"exe"))!=d.GameExe)
                            return new NnmConfigResult{Status="Conflict",Reason="Existing draft is for another version; review it before replacing."};
                        foreach(var p in Obj(Get(prior,"changes"))??new Dictionary<string,object>())staged[p.Key]=p.Value;
                        foreach(var p in Obj(Get(prior,"baseline"))??new Dictionary<string,object>())baseline[p.Key]=p.Value;
                    }
                    foreach(var p in validated){staged[p.Key]=p.Value;if(!d.IsDraft&&!baseline.ContainsKey(p.Key))baseline[p.Key]=d.Baseline[p.Key];}
                    var draft=new Dictionary<string,object>{{"exe",d.GameExe},{"version",d.Version},{"preset",d.RequestedPreset},{"changes",staged},{"baseline",baseline}};
                    WriteDraft(path,draft);
                    return new NnmConfigResult{Status="Pending",Reason=d.IsDraft?"Saved for installation.":"Saved for application after the game exits."};
                }
                // The current official preset is resolved again against the actual
                // game output and scene evidence. Persist only the request here;
                // PrepareProfile already records the selected slot and explicit overrides.
                if(d.SingleProfiles&&Object.Equals(Get(d.Contract,"pipelineRequest"),true)){
                    var officialIndex=Array.IndexOf(SlotIds.Take(3).ToArray(),d.RequestedPreset);
                    if(officialIndex>=0){
                        var name=new[]{"low_latency","balanced","smooth"}[officialIndex];
                        var key="NNMPipelinePresetRequest";
                        validated[key]=Validate(d.Fields.Single(f=>f.Key==key),Guid.NewGuid().ToString("N")+":"+name);
                    }else if((d.PipelineStatus=="pending"||d.PipelineStatus=="applying")&&
                             (SlotIds.Skip(3).Contains(d.RequestedPreset)||d.Fields.Any(f=>f.SlotManaged&&validated.ContainsKey(f.Key)))){
                        // A new Custom profile or manual scene/FG/quality edit
                        // supersedes the prior not-yet-applied official intent.
                        validated["NNMPipelinePresetRequest"]="";
                    }
                }
                return SaveInstalled(d,validated,preferEdits);
            } catch(Exception ex){return new NnmConfigResult{Status="Error",Reason=ex.Message};}
        }
        void WriteDraft(string path,object doc)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            var bytes=new UTF8Encoding(false).GetBytes(Json().Serialize(doc));
            WriteAtomic(path,bytes,File.Exists(path)?Hash(File.ReadAllBytes(path)):null);
        }
        public NnmConfigResult ApplyDraft(NnmConfigDocument d,bool preferEdits=false)
        {
            if(d.IsDraft)return new NnmConfigResult{Status="Pending",Reason="Game is not installed."};
            if(d.Running||IsRunning(d))return new NnmConfigResult{Status="Pending",Reason="Wait for the game to exit before applying configuration."};
            var path=DraftPath(d);if(!File.Exists(path))return new NnmConfigResult{Status="Ready",Reason="No pending configuration."};
            try{
                var doc=Obj(Json().DeserializeObject(File.ReadAllText(path,Encoding.UTF8)));
                if(Str(Get(doc,"version"))!=d.Version||Str(Get(doc,"exe"))!=d.GameExe)return new NnmConfigResult{Status="Conflict",Reason="Pending configuration belongs to a different installed version."};
                d.RequestedPreset=Str(Get(doc,"preset"));
                var baseline=Obj(Get(doc,"baseline"));
                if(baseline!=null)foreach(var p in baseline)d.Baseline[p.Key]=Str(p.Value);
                var result=Save(d,Obj(Get(doc,"changes")).ToDictionary(p=>p.Key,p=>Str(p.Value)),preferEdits);
                if(result.Status=="Saved")File.Delete(path);
                return result;
            }catch(Exception ex){return new NnmConfigResult{Status="Error",Reason=ex.Message};}
        }
        public Dictionary<string,string> PreviewDraft(NnmConfigDocument d)
        {
            var path=DraftPath(d);if(!File.Exists(path))return new Dictionary<string,string>();
            var doc=Obj(Json().DeserializeObject(File.ReadAllText(path,Encoding.UTF8)));
            if(Str(Get(doc,"version"))!=d.Version||Str(Get(doc,"exe"))!=d.GameExe)throw new InvalidOperationException("Pending configuration belongs to a different installed version.");
            var result=new Dictionary<string,string>();
            foreach(var pair in Obj(Get(doc,"changes"))??new Dictionary<string,object>()){
                var field=d.Fields.FirstOrDefault(f=>f.Key==pair.Key);
                if(field==null)throw new InvalidOperationException("Pending field is not available: "+pair.Key);
                result[pair.Key]=Validate(field,Str(pair.Value));
            }
            return result;
        }
        NnmConfigResult SaveInstalled(NnmConfigDocument d,Dictionary<string,string> changes,bool preferEdits,string customId=null,string customName=null,Dictionary<string,string> customChanges=null,bool renameOnly=false,Dictionary<string,object> importedSlot=null)
        {
            if(d.Contract==null)throw new InvalidOperationException("No verified version contract.");
            var docs=new Dictionary<string,NnmIni>(StringComparer.OrdinalIgnoreCase);
            var conflicts=new List<NnmConfigConflict>();
            foreach(var pair in changes)
            {
                var f=d.Fields.First(x=>x.Key==pair.Key);var path=OwnerPath(d,f);
                if(path==null)throw new InvalidOperationException("No verified configuration owner: "+f.Key);
                if(!docs.ContainsKey(path))docs[path]=new NnmIni(path);
                var ini=docs[path];var current=ini.Read(OwnerSection(f),OwnerKey(f));string before;d.Baseline.TryGetValue(f.Key,out before);
                int configVersion;var savedVersion=ini.Read(RuntimeSection,"ConfigVersion");
                if(savedVersion!=null&&(!Int32.TryParse(savedVersion,out configVersion)||configVersion>Convert.ToInt32(Get(d.Contract,"configVersion"),Inv)))throw new InvalidOperationException("The game configuration now belongs to a newer or invalid schema; reload before saving.");
                if(f.VersionKey!=null&&!PolicyWritable(f,ini))throw new InvalidOperationException("Newer or invalid game configuration is read-only: "+f.Key);
                if(!preferEdits&&!Equal(before,current)&&!Equal(current,pair.Value))conflicts.Add(new NnmConfigConflict{Key=f.Key,Baseline=before,Current=current,Proposed=pair.Value});
            }
            if(conflicts.Count>0)return new NnmConfigResult{Status="Conflict",Reason="Game configuration changed. Review the conflicting settings.",Conflicts=conflicts};
            foreach(var pair in changes){var f=d.Fields.First(x=>x.Key==pair.Key);var ini=docs[OwnerPath(d,f)];ini.Edit(OwnerSection(f),OwnerKey(f),pair.Value);if(f.VersionKey!=null)ini.Edit(RuntimeSection,f.VersionKey,f.VersionValue.ToString(Inv));}
            // The native runtime independently validates cross-field requests. Catch
            // the common pair here using the current merged values, not stale inputs.
            foreach(var ini in docs.Values)for(int p=1;p<=4;p++){
                string prefix=p==1?"NRControlMask":"NRPass"+p+"ControlMask";
                var near=ini.Read(RuntimeSection,prefix+"DepthNear");var far=ini.Read(RuntimeSection,prefix+"DepthFar");
                double a,b;if(near!=null&&far!=null&&Double.TryParse(near,NumberStyles.Float,Inv,out a)&&Double.TryParse(far,NumberStyles.Float,Inv,out b)&&a>=b)throw new InvalidDataException("Depth Far must be greater than Depth Near.");
            }
            var written=new List<Tuple<string,byte[],string>>();
            var staged=new List<Tuple<string,byte[],string>>();FileStream profileLock=null;
            string journal=JournalPath(d);bool journalCreated=false;
            try{
                PrepareProfile(d,docs,staged,changes,out profileLock,customId,customName,customChanges,renameOnly,importedSlot);
                foreach(var ini in docs.Values){
                    var after=ini.Bytes();if(ini.Hash==Hash(after))continue;
                    staged.Add(Tuple.Create(ini.Path,after,ini.Hash));
                }
                if(staged.Count>0){
                    var entries=new List<object>();
                    foreach(var item in staged){
                        var prior=File.Exists(item.Item1)?File.ReadAllBytes(item.Item1):null;
                        if((prior==null?null:Hash(prior))!=item.Item3)throw new IOException("Configuration changed before transaction preparation; reload.");
                        entries.Add(new Dictionary<string,object>{{"path",item.Item1},{"beforeHash",item.Item3},{"before",prior==null?null:Convert.ToBase64String(prior)},{"afterHash",Hash(item.Item2)}});
                    }
                    Directory.CreateDirectory(Path.GetDirectoryName(journal));
                    var record=new Dictionary<string,object>{{"format","nr-nexus-nnm-config-transaction"},{"exe",d.GameExe},{"version",d.Version},{"entries",entries}};
                    WriteAtomic(journal,new UTF8Encoding(false).GetBytes(Json().Serialize(record)),null);journalCreated=true;
                }
                foreach(var item in staged){
                    var prior=File.Exists(item.Item1)?File.ReadAllBytes(item.Item1):null;
                    WriteAtomic(item.Item1,item.Item2,item.Item3);
                    written.Add(Tuple.Create(item.Item1,prior,Hash(item.Item2)));
                }
                if(journalCreated)File.Delete(journal);
            }catch(Exception ex){
                var failure=new List<string>();
                foreach(var x in written.AsEnumerable().Reverse()){
                    try{
                        if(!File.Exists(x.Item1)||Hash(File.ReadAllBytes(x.Item1))!=x.Item3)throw new IOException("File changed during rollback.");
                        if(x.Item2==null)File.Delete(x.Item1);
                        else WriteAtomic(x.Item1,x.Item2,x.Item3);
                    }catch(Exception re){failure.Add(re.Message);}
                }
                if(failure.Count>0)throw new IOException(ex.Message+"; rollback requires attention: "+String.Join("; ",failure));
                if(journalCreated&&File.Exists(journal))File.Delete(journal);
                throw;
            }finally{if(profileLock!=null)profileLock.Dispose();}
            foreach(var pair in changes){
                d.Baseline[pair.Key]=pair.Value;
                var field=d.Fields.First(x=>x.Key==pair.Key);
                field.Value=pair.Value;field.Explicit=pair.Value!=null;
            }
            if(changes.ContainsKey("NRDLSSSRMode")||changes.ContainsKey("NRSceneFeed"))d.LegacyDlaa=false;
            if(changes.ContainsKey("NNMPipelinePresetRequest"))d.PipelineStatus=String.IsNullOrEmpty(changes["NNMPipelinePresetRequest"])?null:"pending";
            if(customId!=null||!String.IsNullOrEmpty(d.RequestedPreset)){d.RequestedPreset=null;ReadProfile(d,docs);}
            return new NnmConfigResult{Status="Saved",Reason=customId!=null?"Custom slot saved. Select it to apply its settings.":"Saved. Settings are read at the next game launch."};
        }
        public NnmConfigResult SaveCustomSlot(NnmConfigDocument d,string slotId,string name,IDictionary<string,string> changes=null,bool preferEdits=false)
        {
            return UpdateCustomSlot(d,slotId,name,changes,preferEdits,false);
        }
        public NnmConfigResult RenameCustomSlot(NnmConfigDocument d,string slotId,string name)
        {
            return UpdateCustomSlot(d,slotId,name,null,false,true);
        }
        NnmConfigResult UpdateCustomSlot(NnmConfigDocument d,string slotId,string name,IDictionary<string,string> changes,bool preferEdits,bool renameOnly,Dictionary<string,object> importedSlot=null)
        {
            try{
                if(d.Contract==null||d.IsDraft)return new NnmConfigResult{Status="Error",Reason="Install this game before creating custom profile slots."};
                if(d.Running||IsRunning(d))return new NnmConfigResult{Status="Pending",Reason="Close the game before editing its profile slots."};
                if(File.Exists(JournalPath(d)))return new NnmConfigResult{Status="RecoveryRequired",Reason="Recover the interrupted configuration save first."};
                if(!SlotIds.Skip(3).Contains(slotId)||String.IsNullOrWhiteSpace(name)||new UTF8Encoding(false,true).GetByteCount(name)>128)throw new InvalidDataException("Enter a valid custom slot name within 128 UTF-8 bytes.");
                var runtime=d.CarrierIni??d.NativeIni;
                var current=new NnmIni(runtime);
                int cfgVersion;var stored=current.Read(RuntimeSection,"ConfigVersion");
                if(stored!=null&&(!Int32.TryParse(stored,out cfgVersion)||cfgVersion>Convert.ToInt32(Get(d.Contract,"configVersion"),Inv)))throw new InvalidDataException("The game configuration is newer than this contract.");
                var preset=Obj(Get(Obj(Get(d.Contract,"presets")),"official_balanced"));
                var quality=d.Fields.Where(f=>d.SingleProfiles?f.SlotManaged:PictureField(f)||f.Key=="NRPresentGuides"&&preset!=null&&preset.ContainsKey(f.Key)).ToDictionary(f=>f.Key);
                var edited=new Dictionary<string,string>();var conflicts=new List<NnmConfigConflict>();
                if(changes!=null)foreach(var pair in changes){
                    // The shared edit buffer also contains pending game imports.
                    if(pair.Key==GuideKey&&ArchivesGuides(d))continue;
                    NnmConfigField field;if(!quality.TryGetValue(pair.Key,out field))throw new InvalidDataException("Not an NR quality setting: "+pair.Key);
                    var value=Validate(field,pair.Value);var actual=current.Read(RuntimeSection,pair.Key);string baseline;d.Baseline.TryGetValue(pair.Key,out baseline);
                    if(!preferEdits&&!Equal(baseline,actual)&&!Equal(actual,value))conflicts.Add(new NnmConfigConflict{Key=pair.Key,Baseline=baseline,Current=actual,Proposed=value});
                    edited[pair.Key]=value;
                }
                if(conflicts.Count>0)return new NnmConfigResult{Status="Conflict",Reason="Game configuration changed. Review the conflicting settings.",Conflicts=conflicts};
                // Snapshot only. Do not apply any settings to the game until the player selects this slot.
                return SaveInstalled(d,new Dictionary<string,string>(),false,slotId,name,edited,renameOnly,importedSlot);
            }catch(Exception e){return new NnmConfigResult{Status="Error",Reason=e.Message};}
        }
        public NnmConfigResult RecoverConfiguration(NnmConfigDocument d)
        {
            var path=JournalPath(d);
            if(!File.Exists(path))return new NnmConfigResult{Status="Ready",Reason="No interrupted configuration save."};
            if(d.Running||IsRunning(d))return new NnmConfigResult{Status="Pending",Reason="Wait for the game to exit before recovery."};
            try{
                var record=Obj(Json().DeserializeObject(File.ReadAllText(path,Encoding.UTF8)));
                if(Str(Get(record,"format"))!="nr-nexus-nnm-config-transaction"||Str(Get(record,"exe"))!=d.GameExe||Str(Get(record,"version"))!=d.Version)throw new InvalidDataException("Interrupted configuration does not match the selected game and version.");
                var entries=(Get(record,"entries") as System.Collections.IEnumerable).Cast<object>().Select(Obj).ToList();
                var permitted=new[]{d.NativeIni,d.SourceIni,d.CarrierIni}.Where(x=>x!=null).ToList();
                var unique=new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach(var e in entries){
                    var target=Path.GetFullPath(Str(Get(e,"path")));
                    if(!unique.Add(target))throw new InvalidDataException("Duplicate configuration recovery destination.");
                    bool direct=permitted.Contains(target,StringComparer.OrdinalIgnoreCase);
                    var rel=target.StartsWith(profileRoot.TrimEnd(Path.DirectorySeparatorChar)+Path.DirectorySeparatorChar,StringComparison.OrdinalIgnoreCase)?target.Substring(profileRoot.TrimEnd(Path.DirectorySeparatorChar).Length+1):"";
                    if(!direct&&!Regex.IsMatch(rel,@"^[a-f0-9]{32}\\slots\.json(?:\.resource-strategy\.json)?$",RegexOptions.IgnoreCase))throw new InvalidDataException("Interrupted configuration contains an unexpected destination.");
                    var current=File.Exists(target)?Hash(File.ReadAllBytes(target)):null;
                    if(current!=Str(Get(e,"beforeHash"))&&current!=Str(Get(e,"afterHash")))throw new IOException("Configuration was edited after the interruption. No recovery files were changed.");
                    var backup=Str(Get(e,"before"));
                    if((backup==null?null:Hash(Convert.FromBase64String(backup)))!=Str(Get(e,"beforeHash")))throw new InvalidDataException("Configuration recovery backup does not match its receipt.");
                }
                foreach(var e in entries.AsEnumerable().Reverse()){
                    var target=Path.GetFullPath(Str(Get(e,"path")));var current=File.Exists(target)?Hash(File.ReadAllBytes(target)):null;
                    var beforeHash=Str(Get(e,"beforeHash"));if(current==beforeHash)continue;
                    var encoded=Str(Get(e,"before"));
                    if(encoded==null)File.Delete(target);
                    else {var bytes=Convert.FromBase64String(encoded);if(Hash(bytes)!=beforeHash)throw new InvalidDataException("Configuration recovery backup does not match its receipt.");WriteAtomic(target,bytes,current);}
                }
                File.Delete(path);d.RecoveryRequired=false;
                return new NnmConfigResult{Status="Restored",Reason="Interrupted configuration save recovered. Reopen settings."};
            }catch(Exception ex){return new NnmConfigResult{Status="Error",Reason=ex.Message};}
        }
        static void WriteAtomic(string path,byte[] bytes,string before)
        {
            if(!Directory.Exists(Path.GetDirectoryName(path)))throw new DirectoryNotFoundException("Configuration owner directory does not exist.");
            string tmp=path+".nnm-"+Guid.NewGuid().ToString("N")+".tmp";
            try{
                using(var f=new FileStream(tmp,FileMode.CreateNew,FileAccess.Write,FileShare.None)){f.Write(bytes,0,bytes.Length);f.Flush(true);}
                var current=File.Exists(path)?Hash(File.ReadAllBytes(path)):null;
                if(current!=before)throw new IOException("Configuration changed before saving; reload.");
                if(before==null)File.Move(tmp,path);else File.Replace(tmp,path,null,true);
            }finally{if(File.Exists(tmp))File.Delete(tmp);}
        }
        const string GuideKey="NRPresentGuides";
        internal static bool PictureField(NnmConfigField f){return f.Scope=="quality"||f.Scope=="multipass";}
        // Legacy FG=2 was an enabled switch with a separate input policy.
        // Preserve the integer in a Full archive, but offer one checkbox.
        internal static bool FgSwitch(NnmConfigDocument d,NnmConfigField f){
            return d.UnifiedScene&&f.Key=="NRIndependentFG";
        }
        internal static bool SwitchOn(NnmConfigDocument d,NnmConfigField f,string raw){
            return raw=="1"||String.Equals(raw,"true",StringComparison.OrdinalIgnoreCase)||(raw=="2"&&FgSwitch(d,f));
        }
        const string UnifiedRatio="NRDLSSSRUnifiedRatio",GlobalRatio="NRDLSSSRGlobalRatio",NativeRatio="NRDLSSSRRatioNativeAA";
        static bool HasSavedRatio(string value){
            uint points;
            return UInt32.TryParse(value,NumberStyles.None,Inv,out points)&&points>=3333&&points<=10000;
        }
        // Match the in-game size preview. Legacy per-mode values only take
        // precedence while that bank is active and at least one ratio is set.
        internal static string SrSizeChoice(NnmConfigDocument d,Func<NnmConfigField,string> read){
            var unified=d.Fields.Single(f=>f.Key==UnifiedRatio);
            if(SwitchOn(d,unified,read(unified))){
                var points=read(d.Fields.Single(f=>f.Key==GlobalRatio));
                if(points==""||HasSavedRatio(points))return "percent";
            }else if(d.Fields.Any(f=>f.Key.StartsWith("NRDLSSSRRatio",StringComparison.Ordinal)&&HasSavedRatio(read(f)))){
                return "inherited";
            }
            return read(d.Fields.Single(f=>f.Key=="NRDLSSSRMode"));
        }
        static bool ReducedRatio(string value){
            uint points;
            return UInt32.TryParse(value,NumberStyles.None,Inv,out points)&&points>=3333&&points<10000;
        }
        // Mirror sr::MigrateLegacyDlaa. A sparse import inherits missing values
        // from the current projection and never replaces an active local target.
        static void MigrateLegacyDlaa(NnmConfigDocument d,IDictionary<string,string> changes,bool opening){
            Func<string,string> read=key=>changes.ContainsKey(key)?changes[key]:d.Fields.Single(f=>f.Key==key).Value;
            bool active=read("NRUnifiedDLSSSR")=="1";
            if(active&&!opening&&!changes.ContainsKey("NRUnifiedDLSSSR"))return;
            bool unified=read(UnifiedRatio)=="1";
            if(!active&&unified&&ReducedRatio(read(GlobalRatio))){
                changes[UnifiedRatio]="0";
                unified=false;
            }
            changes["NRUnifiedDLSSSR"]="1";
            changes["NRDLSSSRMode"]=active||(!unified&&ReducedRatio(read(NativeRatio)))?"0":"6";
        }
        static bool IsSceneControl(string key){return key=="NRSceneFeed"||key=="NRDLSSSRMode"||key=="NRUnifiedDLSSSR";}
        internal static bool ExplicitChoice(NnmConfigDocument d,NnmConfigField f){
            if(d.SingleProfiles&&!f.Explicit&&(f.InheritMissing||f.Key=="NRDLSSSRPreset"))return true;
            return d.UnifiedScene&&((IsSceneControl(f.Key)&&(!f.Explicit||d.LegacyDlaa))||(f.Key=="NRFrameGenerationInput"&&!f.Explicit));
        }
        static bool Retired(string key){
            return key=="NRTemporalGuideEstimation"||key=="NRSceneTAA"||key=="NRSceneMotionPolicy"||key=="NRNativeDlaa";
        }
        static void ValidateArchivedGuide(object value){
            if(!(value is int)||(int)value<0||(int)value>2)throw new InvalidDataException("Invalid legacy value: "+GuideKey);
        }
        static bool ArchivedGuide(NnmConfigField f){return f.Key==GuideKey&&f.Scope=="internal";}
        static bool ArchivesGuides(NnmConfigDocument d){return d.Fields.Any(ArchivedGuide);}
        static bool Scope(NnmConfigField f,string scope,int passes)
        {
            if(!f.PresetShareable)return false;
            if(ArchivedGuide(f))return scope=="full";
            return f.Scope!="internal"&&(scope=="full"||f.Scope=="quality"||scope=="quality-multipass"&&f.Scope=="multipass"&&f.Stage<=passes);
        }
        static IEnumerable<string> RateKeys(NnmConfigDocument d,string name){
            return ((System.Collections.IEnumerable)Get(d.Contract,name)).Cast<string>();
        }
        // Mirror fg_route_config::MfgRate using the raw key groups of this build.
        static bool ImplicitMfgRate(NnmConfigDocument d,Func<string,string> read){
            if(RateKeys(d,"mfgRateKeys").Any(k=>read(k)!=null))return false;
            uint backend,model,legacy;
            var configured=UInt32.TryParse(read("NRIndependentFGBackend"),NumberStyles.None,Inv,out backend)&&backend<=3;
            if(configured&&backend==1&&UInt32.TryParse(read("NRIndependentXeFGStreamline"),NumberStyles.None,Inv,out legacy)&&legacy==1)return false;
            bool independent=configured?backend!=3:!(UInt32.TryParse(read("NRDLSSMFGModel"),NumberStyles.None,Inv,out model)&&model<=3);
            return !independent||!RateKeys(d,"localRateKeys").Any(k=>read(k)!=null);
        }
        static readonly string[] SparseFgKeys={"NRIndependentFG","NRFrameGenerationInput","NRIndependentFGBackend","NRDLSSMFGModel","NRStreamlineLimiter","NRStreamlineLimitFps"};
        const string SlotPrefix="nr-nexus-slot/";
        static string SlotCreator(NnmConfigDocument d){
            return d.SingleProfiles?Str(Get(d.Contract,"slotCreator")):null;
        }
        // A saved Slot has two projections. Only the active one can reach the INI.
        static Dictionary<string,string> ReadSlotFields(NnmConfigDocument d,IDictionary<string,object> settings,Dictionary<string,object> snapshot){
            var live=new Dictionary<string,string>(StringComparer.Ordinal);
            foreach(var pair in settings){
                var field=d.Fields.FirstOrDefault(f=>f.Key==pair.Key);
                if(pair.Key=="NRNativeDlaa"){
                    if(!(pair.Value is int)||((int)pair.Value!=0&&(int)pair.Value!=1))throw new InvalidDataException("Invalid archived DLAA setting.");
                }else if(pair.Key==GuideKey)ValidateArchivedGuide(pair.Value);
                else{
                    if(field==null||(!field.SlotManaged&&!field.SlotArchive))continue;
                    var value=pair.Value;
                    if(field.Kind=="boolean"?!(value is bool):!(value is int||value is long||value is decimal||value is double))
                        throw new InvalidDataException("Invalid profile field type: "+pair.Key);
                    var normalized=Validate(field,ValueString(value,field.Kind));
                    if(field.SlotManaged)live[pair.Key]=normalized;
                }
                if(snapshot!=null)snapshot[pair.Key]=pair.Value;
            }
            return live;
        }
        public NnmConfigResult ImportCustomSlot(NnmConfigDocument d,string path,string slotId,string name){
            var snapshot=new Dictionary<string,object>(StringComparer.Ordinal);
            ReadPreset(d,path,snapshot);
            if(snapshot.Count==0)throw new InvalidDataException("The profile contains no applicable settings.");
            var target=Slot(d,slotId);
            if(Object.Equals(Get(target,"populated"),true)){
                var existing=Obj(Get(target,"snapshot"));
                if(existing==null)throw new InvalidDataException("Invalid custom slot.");
                var merged=new Dictionary<string,object>(existing,StringComparer.Ordinal);
                foreach(var pair in snapshot)merged[pair.Key]=pair.Value;
                snapshot=merged;
            }
            return UpdateCustomSlot(d,slotId,name,null,false,false,snapshot);
        }
        public Dictionary<string,string> ImportPreset(NnmConfigDocument d,string path){
            return ReadPreset(d,path,null);
        }
        Dictionary<string,string> ReadPreset(NnmConfigDocument d,string path,Dictionary<string,object> snapshot)
        {
            var bytes=File.ReadAllBytes(path);if(bytes.Length>256*1024)throw new InvalidDataException("Preset exceeds 256 KiB.");
            var root=Obj(Json().DeserializeObject(new UTF8Encoding(false,true).GetString(bytes).TrimStart('\ufeff')));
            var scope=Str(Get(root,"scope"));
            if(Str(Get(root,"format"))!="nr-nexus-preset"||Str(Get(root,"schema_version"))!="1"||!(new[]{"quality","quality-multipass","full"}.Contains(scope)))throw new InvalidDataException("Unsupported preset format, schema or scope.");
            var settings=Obj(Get(root,"settings"));if(settings==null||settings.Count>512)throw new InvalidDataException("Invalid preset settings.");
            var metadata=Obj(Get(root,"metadata"));
            if((root.ContainsKey("metadata")&&metadata==null)||(metadata!=null&&metadata.ContainsKey("created_with")&&!(metadata["created_with"] is string)))
                throw new InvalidDataException("Invalid preset metadata.");
            var creator=Str(Get(metadata,"created_with"));
            if(creator!=null&&creator.StartsWith(SlotPrefix,StringComparison.Ordinal)){
                if(scope!="full"||creator!=SlotCreator(d))throw new InvalidDataException("Unsupported Slot version or scope.");
                var live=ReadSlotFields(d,settings,snapshot);
                if(snapshot==null)d.ImportedUnknown.Clear();
                return live;
            }
            if(snapshot!=null)throw new InvalidDataException("Select an exported custom slot.");
            if(d.SingleProfiles&&scope=="full"){
                // Old Full files stored a multiplier alone for fixed mode.
                // A marked Slot returns above and preserves the missing dynamic flag.
                foreach(var prefix in new[]{"NRDLSSMFG","NRIndependentVFG","NRIndependentXeFG"}){
                    var multiplier=prefix+(prefix=="NRIndependentXeFG"?"Frames":"Multiplier");
                    if(settings.ContainsKey(multiplier)&&!settings.ContainsKey(prefix+"Dynamic"))settings[prefix+"Dynamic"]=0;
                }
            }
            bool legacyFull=d.UnifiedScene&&scope=="full"&&!settings.ContainsKey("NRSceneFeed")&&!settings.ContainsKey("NRDLSSSRMode");
            if(legacyFull&&d.Fields.Any(f=>(d.SingleProfiles?f.SharedMotion:f.SlotArchive)&&settings.ContainsKey(f.Key))){
                var refinement=d.Fields.Single(f=>f.Key=="NRAmdFlowRefinement");
                var value=Get(settings,refinement.Key);
                if(!(value is int)||(int)value<refinement.Minimum||(int)value>refinement.Maximum)
                    settings[refinement.Key]=Int32.Parse(refinement.Default,Inv);
            }
            var changes=new Dictionary<string,string>();d.ImportedUnknown.Clear();
            bool archived=ArchivesGuides(d);
            int passes=4;object pass;
            if(settings.TryGetValue("NRPasses",out pass))Int32.TryParse(Str(pass),out passes);
            else if(archived&&scope=="quality-multipass"){
                var current=d.Fields.First(f=>f.Key=="NRPasses");
                passes=Int32.Parse(Validate(current,current.Value),Inv);
            }
            foreach(var pair in settings){
                if(d.UnifiedScene&&Retired(pair.Key))continue;
                if(archived&&pair.Key=="NRTemporalGuideEstimation")continue;
                var f=d.Fields.FirstOrDefault(x=>x.Key==pair.Key);
                if(f!=null&&!f.PresetShareable)continue;
                if(f==null||f.Availability!="Available"){
                    if(!archived||pair.Key!=GuideKey)d.ImportedUnknown[pair.Key]=pair.Value;
                    continue;
                }
                if(ArchivedGuide(f)){
                    // Old Quality files can carry this integer too. It is never
                    // applied as a live source preference or a per-pass option.
                    ValidateArchivedGuide(pair.Value);
                }else if(!Scope(f,scope,passes))continue;
                if(f.AllowAbsent&&pair.Value==null){changes[pair.Key]=null;continue;}
                if(f.Kind=="boolean"&&!(pair.Value is bool))throw new InvalidDataException("Expected boolean preset field: "+pair.Key);
                if((f.Kind=="number"||f.Kind=="integer")&&(pair.Value is string||pair.Value is bool||pair.Value==null))throw new InvalidDataException("Expected numeric preset field: "+pair.Key);
                changes[pair.Key]=Validate(f,ValueString(pair.Value,f.Kind));
            }
            // Only a Full import can carry a legacy SR request. A Slot, an
            // ordinary quality file, or an explicit new marker never implies DLAA.
            if(legacyFull&&Object.Equals(Get(settings,"NRNativeDlaa"),1)){
                object estimation;
                if(settings.TryGetValue("NRTemporalGuideEstimation",out estimation)
                    ?Object.Equals(estimation,true)||Object.Equals(estimation,1):d.LegacyEstimation){
                    MigrateLegacyDlaa(d,changes,false);
                }
            }
            return changes;
        }
        public void ExportPreset(NnmConfigDocument d,string path,string scope,IDictionary<string,string> pending=null,string slotId=null)
        {
            if(!(new[]{"quality","quality-multipass","full"}.Contains(scope)))throw new InvalidDataException("Unsupported preset scope.");
            int passes=4;var pass=d.Fields.FirstOrDefault(f=>f.Key=="NRPasses");if(pass!=null){string proposed;Int32.TryParse(pending!=null&&pending.TryGetValue(pass.Key,out proposed)?Validate(pass,proposed):pass.Value,out passes);}
            var values=new Dictionary<string,object>(StringComparer.Ordinal);
            var creator=d.Version;
            var name=Path.GetFileNameWithoutExtension(path);
            if(slotId!=null){
                var slot=Slot(d,slotId);
                var snapshot=Obj(Get(slot,"snapshot"));
                if(String.IsNullOrEmpty(SlotCreator(d))||!SlotIds.Skip(3).Contains(slotId)||snapshot==null||!Object.Equals(Get(slot,"populated"),true))
                    throw new InvalidDataException("Select a populated custom slot.");
                var live=ReadSlotFields(d,snapshot,values);
                name=Str(Get(slot,"name"))??slotId;
                if(scope=="full")creator=SlotCreator(d);
                else{
                    passes=live.ContainsKey("NRPasses")?Int32.Parse(live["NRPasses"],Inv):1;
                    values=d.Fields.Where(f=>f.SlotManaged&&live.ContainsKey(f.Key)&&Scope(f,scope,passes)).ToDictionary(f=>f.Key,f=>snapshot[f.Key]);
                }
            }else{
                values=new Dictionary<string,object>(d.ImportedUnknown,StringComparer.Ordinal);
                Func<string,string> read=key=>{
                    string raw;
                    if(pending!=null&&pending.TryGetValue(key,out raw))return raw;
                    return d.Baseline.TryGetValue(key,out raw)?raw:null;
                };
                bool sparse=d.SingleProfiles&&scope=="full";
                bool automatic=sparse&&ImplicitMfgRate(d,read);
            foreach(var f in d.Fields.Where(f=>f.Availability=="Available"&&Scope(f,scope,passes))){
                string proposed;var rawValue=pending!=null&&pending.TryGetValue(f.Key,out proposed)?proposed:f.Value;
                if(rawValue==null)continue;
                if(d.UnifiedScene&&f.Key=="NRFrameGenerationInput"&&!f.Explicit&&(pending==null||!pending.ContainsKey(f.Key)))continue;
                if(sparse&&read(f.Key)==null&&(SparseFgKeys.Contains(f.Key)||RateKeys(d,"localRateKeys").Contains(f.Key)))continue;
                if(automatic&&RateKeys(d,"mfgRateKeys").Contains(f.Key))continue;
                var raw=Validate(f,sparse&&f.Key=="NRDLSSMFGDynamic"&&read(f.Key)==null?"0":rawValue);
                if(raw==null)continue;
                values[f.Key]=f.Kind=="boolean"?(object)(raw=="1"):f.Kind=="integer"?(object)Int64.Parse(raw,Inv):f.Kind=="number"?(object)Double.Parse(raw,Inv):raw;
            }
            }
            if(slotId!=null&&new UTF8Encoding(false,true).GetByteCount(name)>128)throw new InvalidDataException("Slot name exceeds 128 UTF-8 bytes.");
            var output=new Dictionary<string,object>{{"format","nr-nexus-preset"},{"schema_version",1},{"metadata",new Dictionary<string,object>{{"name",name},{"created_with",creator}}},{"scope",scope},{"settings",values}};
            var bytes=new UTF8Encoding(false).GetBytes(Json().Serialize(output));
            if(bytes.Length>256*1024||values.Count>512)throw new InvalidDataException("Preset too large.");
            WriteAtomic(path,bytes,File.Exists(path)?Hash(File.ReadAllBytes(path)):null);
        }
    }
}
