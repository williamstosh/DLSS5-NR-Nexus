// SPDX-License-Identifier: MIT
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Web.Script.Serialization;
using NexusSetup;
class NnmConfigHarness {
 static int count=0;
 static void Check(bool value,string name){if(!value)throw new Exception("FAILED: "+name);++count;Console.WriteLine("PASS "+name);}
 static Dictionary<string,string> Change(string key,string value){return new Dictionary<string,string>{{key,value}};}
 static NnmConfigField Field(NnmConfigDocument d,string key){return d.Fields.Single(f=>f.Key==key);}
 static void TestRestoreAdapters(NnmConfigService svc,string exe,string version,string root){
    var ini=Path.Combine(root,"restore-adapters-"+version+".ini");
    const string scope="NRPresentRestoreScope",sdr="NRPresentSdrRestorePolicy",hdr="NRPresentHdrPedestalPolicy";
    const string hook="EnableHooks";
    File.WriteAllText(ini,"[RenoDX.DLSS5]\n");
    Func<NnmConfigDocument> open=()=>svc.Open(exe,version,ini);
    var d=open();
    Check(Field(d,scope).Value=="1"&&!Field(d,scope).Explicit&&Field(d,hdr).Value=="1"&&Field(d,sdr).Value=="1","new restore defaults "+version);
    Check(Field(d,hook).AllowAbsent&&Field(d,hook).Value==null&&Field(d,hook).Choices[""]=="Auto","startup absence remains Auto "+version);
    File.WriteAllText(ini,"[RenoDX.DLSS5]\nNRIntensity=0.5\n");
    d=open();Check(Field(d,scope).Value==null,"existing missing restore scope remains inherited "+version);
    var full=Path.Combine(root,"restore-adapters-"+version+".nrnexus.json");
    svc.ExportPreset(d,full,"full");Check(!File.ReadAllText(full).Contains("\""+scope+"\"")&&!File.ReadAllText(full).Contains("\""+hook+"\""),"shared Full does not invent inherited scope or startup override "+version);
    var requested=new Dictionary<string,string>{{scope,"1"},{sdr,"2"},{hdr,"2"}};
    Check(svc.Save(d,requested).Status=="Saved","save actual restore policies "+version);
    var saved=File.ReadAllText(ini);
    Check(saved.Contains("NRPresentRestoreScopeConfigVersion=1")&&saved.Contains("NRPresentSdrRestoreConfigVersion=1")&&saved.Contains("NRPresentHdrPedestalConfigVersion=1")
        &&requested.All(x=>Field(open(),x.Key).Value==x.Value),"actual policy version pairs and round trip "+version);
    File.WriteAllText(ini,"[RenoDX.DLSS5]\nNRPresentRestoreScope=0\n");
    d=open();Check(Field(d,scope).Value==null&&Field(d,scope).Availability=="Available","incomplete pair remains inherited and is editable "+version);
    Check(svc.Save(d,Change(scope,"0")).Status=="Saved"&&Field(open(),scope).Value=="0"&&File.ReadAllText(ini).Contains("NRPresentRestoreScopeConfigVersion=1"),"explicit final-only repairs actual incomplete pair "+version);
    foreach(var versionKey in new[]{"NRPresentRestoreScopeConfigVersion","NRPresentSdrRestoreConfigVersion","NRPresentHdrPedestalConfigVersion"}){
        File.WriteAllText(ini,"[RenoDX.DLSS5]\n"+versionKey+"=2\nNRIntensity=0.5\n");
        d=open();string key=versionKey.Contains("Scope")?scope:versionKey.Contains("Sdr")?sdr:hdr;
        Check(Field(d,key).Availability=="FutureConfiguration"&&svc.Save(d,Change(key,"1")).Status=="Error","future actual version read-only "+versionKey+" "+version);
        Check(svc.Save(d,Change("NRIntensity","1.25")).Status=="Saved"&&File.ReadAllText(ini).Contains(versionKey+"=2"),"unrelated settings remain editable "+versionKey+" "+version);
    }
    File.WriteAllText(ini,"[RenoDX.DLSS5]\nConfigVersion=1\nNRSdrBlackRestore=2\n");
    Check(Field(open(),sdr).Value=="0","old explicit SDR restore policy remains legacy "+version);
    foreach(var raw in new[]{"0","1","2",""}){
        d=open();Check(svc.Save(d,Change(hook,raw)).Status=="Saved"&&Field(open(),hook).Value==(raw==""?null:raw),"explicit or absent startup hook round trip "+raw+" "+version);
    }
    foreach(var key in new[]{"DX11Source","ForeignNr"}){
        d=open();var raw=key=="DX11Source"?"native":"yield";
        Check(svc.Save(d,Change(key,raw)).Status=="Saved"&&Field(open(),key).Value==raw&&svc.Save(open(),Change(key,"")).Status=="Saved"&&Field(open(),key).Value==null,"startup override returns to actual auto absence: "+key+" "+version);
    }
 }
 static void Main(string[] a){
    var root=a[0];var state=Path.Combine(root,"state");var profiles=Path.Combine(root,"profiles");
    var svc=new NnmConfigService(state,profiles);
    var dir=Path.Combine(root,"native");Directory.CreateDirectory(dir);var exe=Path.Combine(dir,"nnmfixture-native.exe");File.WriteAllBytes(exe,new byte[]{1});
    var ini=Path.Combine(dir,"ReShade.ini");
    File.WriteAllText(ini,"; preserved\r\n[RenoDX.DLSS5]\r\nNRIntensity=0.75\r\nNRHdrBackend=2\r\nFutureUnknown=42\r\n[Other]\r\nfoo=bar\r\n",new UTF8Encoding(true));
    TestRestoreAdapters(svc,exe,"2.3.0",root);
    var d=svc.Open(exe,"2.3.0",ini);
    Check(d.Fields.Count>200,"historical field contract");
    Check(Enumerable.Range(2,3).All(pass=>Field(d,"NRPass"+pass+"ControlMaskFollowPass1").Kind=="boolean"),"historical PassControlMask follows production boolean type");
    Check(Field(d,"NRIndependentFGBackend").Choices["3"]=="NVIDIA DLSS-MFG"&&Field(d,"NRDLSSMFGModel").Choices.Count==0,
        "2.3 retains historical output label and numeric model editor");
    Check(Field(d,"NRFrameGenerationInput").Group=="Frame generation"&&Field(d,"NRPass2Preset").Choices.Count==0
        &&Field(d,"NRAutoFgFallback").Choices.Count==0,"2.3 keeps numeric editors and original FG group");
    Check(Field(d,"NRStreamlineLimiter").Choices.Count==0&&Field(d,"NRPresentMVecUnits").Choices.Count==0
        &&Field(d,"NRDLSSMFGDynamicMaximum").Choices.Count==0,"2.3 retains numeric rate and motion editors");
    Check(Field(d,"NRPresentGuides").Choices["0"]=="Optional"&&Field(d,"NRPresentGuides").Choices["1"]=="Required"&&Field(d,"NRPresentGuides").Choices["2"]=="Never","2.3 guide choice names retain historical meaning");
    Check(NnmConfigService.Translate(d,"zh-Hans","Optional")=="\u53ef\u9009"&&NnmConfigService.Translate(d,"zh-Hans","Required")=="\u5fc5\u9700"&&NnmConfigService.Translate(d,"zh-Hans","Never")=="\u4ece\u4e0d","historical Chinese guide labels match source tag");
    foreach(var locale in new[]{"de","fr","es","it","pt-BR","ru","bg","sl","tr","th","ja","ko","zh-Hans","zh-Hant"})
        Check(new[]{"Optional","Required","Never"}.All(k=>!String.IsNullOrEmpty(NnmConfigService.Translate(d,locale,k))),"historical guide translation "+locale);
    Check(NnmConfigService.Translate(d,"en","Optional")==null&&NnmConfigService.Translate(d,"zh-Hans","not-a-real-label")==null,"versioned label fallback");
    Check(Field(d,"NRIntensity").Value=="0.75","read live native value");
    Check(Field(d,"NRFullscreenMode").Availability=="Available"&&Field(d,"NRFullscreenMode").Owner=="runtime"&&Field(d,"NRFullscreenMode").Default=="0","2.3 native fullscreen uses native INI");
    Check(svc.Save(d,Change("NRFullscreenMode","1")).Status=="Saved"&&File.ReadAllText(ini).Contains("NRFullscreenMode=1")&&svc.Save(d,Change("NRFullscreenMode","2")).Status=="Error","2.3 native fullscreen preserves its original two modes");
    Check(!d.Fields.Any(x=>x.Key=="NRSceneMotionPolicy"),"historical no unreleased scene policy");
    Check(svc.Open(exe,"99.9.9",ini).Fields.Count==0,"unknown version no editable controls");
    File.AppendAllText(ini,"newer=other\r\n");
    var r=svc.Save(d,Change("NRIntensity","1.25"));Check(r.Status=="Saved",r.Reason);
    var result=File.ReadAllText(ini);Check(result.Contains("NRIntensity=1.25")&&result.Contains("FutureUnknown=42")&&result.Contains("newer=other")&&result.Contains("; preserved"),"save preserves unrelated edits");
    Check(File.ReadAllBytes(ini).Take(3).SequenceEqual(new byte[]{239,187,191}),"preserves UTF8 BOM");
    var collision=svc.Open(exe,"2.3.0",ini);File.WriteAllText(ini,result.Replace("NRIntensity=1.25","NRIntensity=0.9"),new UTF8Encoding(true));
    var conflict=svc.Save(collision,Change("NRIntensity","1.5"));Check(conflict.Status=="Conflict"&&conflict.Conflicts[0].Current=="0.9","same field conflict");
    Check(File.ReadAllText(ini).Contains("NRIntensity=0.9"),"conflict no write");
    Check(svc.Save(collision,Change("NRIntensity","1.5"),true).Status=="Saved","explicit prefer edit");
    Check(svc.Save(collision,Change("NRHdrPeakNits","200")).Status=="Error","peak invalid minimum");
    var quality=svc.PresetValues(collision,"official_max");
    Check(quality["NRPasses"]=="2"&&Double.Parse(quality["NRResolutionScale"],System.Globalization.CultureInfo.InvariantCulture)==1&&!quality.ContainsKey("NRHdrBackend"),"real Max template independent HDR");
    var p=svc.Save(collision,quality);Check(p.Status=="Saved",p.Reason);
    var fresh=svc.Open(exe,"2.3.0",ini);
    Check(Field(fresh,"NRHdrBackend").Value=="2"&&Field(fresh,"NRPasses").Value=="2","quality saved and independent");
    Check(Directory.GetFiles(profiles,"slots.json",SearchOption.AllDirectories).Length==1,"slot metadata actual owner");
    var historicalMax=NnmConfigService.Obj(NnmConfigService.Obj(fresh.Profile["slots"])["official_max"]);
    Check(!fresh.SingleProfiles&&NnmConfigService.Obj(historicalMax["overrides"]).Count==0,"historical 2.3 selection retains its profile semantics");
    var bridge=Path.Combine(root,"bridge");Directory.CreateDirectory(bridge);var bexe=Path.Combine(bridge,"nnmfixture-bridge.exe");File.WriteAllBytes(bexe,new byte[]{2});var src=Path.Combine(bridge,"ReShade.ini");var cdir=Path.Combine(bridge,"NR-Nexus-Carrier");Directory.CreateDirectory(cdir);File.WriteAllBytes(Path.Combine(cdir,"nexus-carrier.exe"),new byte[]{3});var carrier=Path.Combine(cdir,"ReShade.ini");
    File.WriteAllText(src,"[RenoDX.DLSS5]\nNRFullscreenMode=0\nOtherSource=keep\n[NR-Nexus-Bridge]\nEnabled=1\n");
    File.WriteAllText(carrier,"[RenoDX.DLSS5]\nNRIntensity=0.5\nOtherCarrier=keep\n");
    var b=svc.Open(bexe,"2.3.0",null,src,carrier);
    r=svc.Save(b,new Dictionary<string,string>{{"NRFullscreenMode","1"},{"NRIntensity","1.1"}});Check(r.Status=="Saved",r.Reason);
    Check(File.ReadAllText(src).Contains("NRFullscreenMode=1")&&!File.ReadAllText(src).Contains("NRIntensity"),"source owner");
    Check(File.ReadAllText(carrier).Contains("NRIntensity=1.1")&&!File.ReadAllText(carrier).Contains("NRFullscreenMode"),"carrier owner");
    Check(File.ReadAllText(ini).Contains("NRPasses=2"),"separate games");
    var draft=svc.Open(bexe,"2.3.0",null);
    r=svc.Save(draft,Change("NRIntensity","1.4"));Check(r.Status=="Pending","uninstalled draft");
    r=svc.Save(draft,Change("NRHdrBackend","1"));Check(r.Status=="Pending","repeat draft merges");
    Check(!File.ReadAllText(carrier).Contains("NRIntensity=1.4"),"draft doesn't modify game");
    r=svc.ApplyDraft(svc.Open(bexe,"2.3.0",null,src,carrier));Check(r.Status=="Saved",r.Reason);
    Check(File.ReadAllText(carrier).Contains("NRIntensity=1.4")&&File.ReadAllText(carrier).Contains("NRHdrBackend=1"),"draft applies verified owner and both fields");
    var running=svc.Open(bexe,"2.3.0",null,src,carrier,true);
    r=svc.Save(running,Change("NRIntensity","1.7"));Check(r.Status=="Pending","running defers write");
    File.WriteAllText(carrier,File.ReadAllText(carrier).Replace("NRIntensity=1.4","NRIntensity=0.6"));
    r=svc.ApplyDraft(svc.Open(bexe,"2.3.0",null,src,carrier));Check(r.Status=="Conflict","pending preserves baseline");
    Check(svc.ApplyDraft(svc.Open(bexe,"2.3.0",null,src,carrier),true).Status=="Saved","deferred conflict user choice");
    var file=Path.Combine(root,"example.nrnexus.json");
    File.WriteAllText(file,"{\"format\":\"nr-nexus-preset\",\"schema_version\":1,\"scope\":\"quality\",\"settings\":{\"NRIntensity\":1.3,\"UnknownFuture\":\"保留\"}}",new UTF8Encoding(false));
    var imported=svc.ImportPreset(fresh,file);Check(imported.Count==1&&imported["NRIntensity"]=="1.3","preset import typed and unknown separated");
    Check(svc.Save(fresh,imported).Status=="Saved","imported known values save");
    var outFile=Path.Combine(root,"export.nrnexus.json");svc.ExportPreset(fresh,outFile,"quality");Check(File.ReadAllText(outFile).Contains("UnknownFuture"),"preserve unknown preset field");
    Check(File.ReadAllText(outFile).Contains("NRIntensity"),"preset scope export");
    var beforeExport=File.ReadAllBytes(ini);
    var previewFile=Path.Combine(root,"preview.nrnexus.json");
    svc.ExportPreset(svc.Open(exe,"2.3.0",ini),previewFile,"quality-multipass",new Dictionary<string,string>{{"NRIntensity","1.875"},{"NRPasses","1"},{"NRPass2Intensity","0.25"}});
    var preview=NnmConfigService.Obj(NnmConfigService.Obj(new JavaScriptSerializer().DeserializeObject(File.ReadAllText(previewFile)))["settings"]);
    Check(Convert.ToDouble(preview["NRIntensity"])==1.875&&Convert.ToInt32(preview["NRPasses"])==1&&!preview.ContainsKey("NRPass2Intensity"),"preset export uses unsaved preview values and effective pass count");
    Check(beforeExport.SequenceEqual(File.ReadAllBytes(ini)),"preview export leaves the live INI unchanged");
    var previewDraft=svc.PreviewDraft(svc.Open(bexe,"2.3.0",null,src,carrier));Check(previewDraft.Count==0,"applied draft removed");
    var pre=File.ReadAllBytes(carrier);var after=Encoding.UTF8.GetBytes(File.ReadAllText(carrier)+"\nInterrupted=1\n");File.WriteAllBytes(carrier,after);
    var pending=Path.Combine(state,"config-pending",NnmConfigService.Hash(Encoding.Unicode.GetBytes(bexe.ToLowerInvariant()))+".json");Directory.CreateDirectory(Path.GetDirectoryName(pending));
    var record=new Dictionary<string,object>{{"format","nr-nexus-nnm-config-transaction"},{"exe",bexe},{"version","2.3.0"},{"entries",new[]{new Dictionary<string,object>{{"path",carrier},{"beforeHash",NnmConfigService.Hash(pre)},{"before",Convert.ToBase64String(pre)},{"afterHash",NnmConfigService.Hash(after)}}}}};
    File.WriteAllText(pending,new JavaScriptSerializer().Serialize(record));
    var recover=svc.Open(bexe,"2.3.0",null,src,carrier);Check(recover.RecoveryRequired,"interrupted configuration detected");
    Check(svc.Save(recover,Change("NRIntensity","0.5")).Status=="RecoveryRequired","pending transaction not overwritten");
    Check(svc.RecoverConfiguration(recover).Status=="Restored"&&pre.SequenceEqual(File.ReadAllBytes(carrier)),"configuration recovery restores exact bytes");
    Check(svc.Save(svc.Open(exe,"2.3.0",ini),Change("NRDLSSSRPreset","100")).Status=="Error","historical contract rejects Recommended");
    Check(svc.Save(svc.Open(exe,"2.3.0",ini),Change("NRDLSSSRPreset","4")).Status=="Error","SR preset discrete validation");
    Check(svc.Save(svc.Open(exe,"2.3.0",ini),Change("NRDLSSSRGlobalRatio","1000")).Status=="Error","SR ratio validation");
    Check(svc.Save(svc.Open(exe,"2.3.0",ini),Change("NRIndependentXeFGHighMultiplierPacing","2")).Status=="Error","pacing discrete validation");
    var csdoc=svc.Open(exe,"2.3.0",ini);
    var iniBefore=File.ReadAllBytes(ini);
    Check(svc.SaveCustomSlot(csdoc,"custom_slot_1","My quality",Change("NRIntensity","1.4")).Status=="Saved","create custom profile from edited NR values");
    Check(iniBefore.SequenceEqual(File.ReadAllBytes(ini)),"custom slot does not apply settings");
    csdoc=svc.Open(exe,"2.3.0",ini);
    Check(csdoc.Presets.Any(x=>x.Id=="custom_slot_1"&&x.Available&&x.Label=="My quality"),"custom profile appears on re-open");
    var slotValues=svc.PresetValues(csdoc,"custom_slot_1");
    Check(Math.Abs(Double.Parse(slotValues["NRIntensity"],System.Globalization.CultureInfo.InvariantCulture)-1.4)<0.00001&&!slotValues.ContainsKey("NRHdrBackend"),"custom quality scope");
    Check(svc.RenameCustomSlot(csdoc,"custom_slot_1","My renamed quality").Status=="Saved","rename populated slot");
    csdoc=svc.Open(exe,"2.3.0",ini);
    Check(Math.Abs(Double.Parse(svc.PresetValues(csdoc,"custom_slot_1")["NRIntensity"],System.Globalization.CultureInfo.InvariantCulture)-1.4)<0.00001,"rename preserves snapshot");
    Check(svc.SaveCustomSlot(csdoc,"custom_slot_2","Invalid",Change("NRHdrBackend","1")).Status=="Error","reject nonquality custom settings");
    var stale=svc.Open(exe,"2.3.0",ini);
    Check(svc.SaveCustomSlot(csdoc,"custom_slot_2","Other quality").Status=="Saved","second slot saves independently");
    Check(svc.RenameCustomSlot(stale,"custom_slot_1","Stale").Status=="Error","stale profile transaction protected");
    var renamed=svc.Open(exe,"2.3.0",ini);
    Check(renamed.Presets.Any(x=>x.Id=="custom_slot_1"&&x.Label=="My renamed quality")&&renamed.Presets.Any(x=>x.Id=="custom_slot_2"&&x.Available),"independent slot names and snapshots");
    Check(svc.SaveCustomSlot(svc.Open(exe,"2.3.0",ini,null,null,true),"custom_slot_3","Running").Status=="Pending","running slot edit requires close");
    Check(svc.SaveCustomSlot(svc.Open(exe,"2.3.0",ini),"official_max","Invalid").Status=="Error","official slot cannot be replaced");
    const string guide="NRPresentGuides";
    Check(Field(renamed,guide).Choices["1"]=="Required"&&quality.ContainsKey(guide),"2.3 retains its active guide policy");
    // Exercise the newer field contract without making a synthetic installable version.
    var archiveIni=Path.Combine(root,"archive.ini");
    File.WriteAllText(archiveIni,"[RenoDX.DLSS5]\nNRPasses=2\n");
    svc=new NnmConfigService(Path.Combine(root,"archive-state"),Path.Combine(root,"archive-profiles"));
    var modern=svc.Open(exe,"2.3.0",archiveIni);
    var meta=Field(modern,guide);meta.Scope="internal";meta.Default=null;meta.Value=null;meta.Choices.Clear();
    var recipes=NnmConfigService.Obj(modern.Contract["presets"]);
    foreach(var recipe in recipes.Values)NnmConfigService.Obj(recipe).Remove(guide);
    Check(!svc.ResetValues(modern,"full").ContainsKey(guide),"full reset leaves archived metadata alone");
    svc.ExportPreset(modern,outFile,"full");
    Check(!File.ReadAllText(outFile).Contains(guide),"missing guide is not exported as zero");
    foreach(var scope in new[]{"quality","quality-multipass","full"})foreach(int n in new[]{0,1,2}){
        var fields=new Dictionary<string,object>{{guide,n},{"NRPass4Stage",1},{"NRTemporalGuideEstimation",true}};
        var sample=new Dictionary<string,object>{{"format","nr-nexus-preset"},{"schema_version",1},{"scope",scope},{"settings",fields}};
        File.WriteAllText(file,new JavaScriptSerializer().Serialize(sample));
        var edits=svc.ImportPreset(modern,file);
        Check(edits[guide]==n.ToString()&&!edits.ContainsKey("NRTemporalGuideEstimation")&&edits.ContainsKey("NRPass4Stage")== (scope=="full"),"legacy integer and sparse pass scope");
        meta.Value=edits[guide];
        svc.ExportPreset(modern,outFile,"full");
        var exported=NnmConfigService.Obj(new JavaScriptSerializer().DeserializeObject(File.ReadAllText(outFile)));
        Check((int)NnmConfigService.Obj(exported["settings"])[guide]==n,"explicit legacy integer survives Full export");
        svc.ExportPreset(modern,outFile,"quality-multipass");
        Check(!File.ReadAllText(outFile).Contains(guide),"ordinary picture export excludes archived guide");
    }
    File.WriteAllText(file,"{\"format\":\"nr-nexus-preset\",\"schema_version\":1,\"scope\":\"full\",\"settings\":{\"NRTemporalGuideEstimation\":false}}");
    Check(svc.ImportPreset(modern,file).Count==0,"local estimation cannot be imported from Full");
    svc.ExportPreset(modern,outFile,"full");
    Check(!File.ReadAllText(outFile).Contains("NRTemporalGuideEstimation")&&meta.Value=="2","excluded estimation cannot leak through unknown fields, missing guide keeps its value");
    var archivedZero=svc.Save(modern,Change(guide,"0")); Check(archivedZero.Status=="Saved"&&File.ReadAllText(archiveIni).Contains("NRPresentGuides=0"),"save archived zero to missing game INI: "+archivedZero.Reason);
    Check(svc.SaveCustomSlot(modern,"custom_slot_1","Legacy").Status=="Saved","new slot with archived game value");
    var custom=NnmConfigService.Obj(NnmConfigService.Obj(modern.Profile["slots"])["custom_slot_1"]);
    Check(!NnmConfigService.Obj(custom["snapshot"]).ContainsKey(guide),"new quality slot omits archived game metadata");
    var slotBytes=File.ReadAllBytes(modern.ProfilePath);
    NnmConfigService.Obj(custom["snapshot"])[guide]="2";
    Check(svc.SaveCustomSlot(modern,"custom_slot_1","Legacy").Status=="Error"&&slotBytes.SequenceEqual(File.ReadAllBytes(modern.ProfilePath)),"reject malformed archived value without rewriting slot");
    NnmConfigService.Obj(custom["snapshot"])[guide]=0;
    Check(!svc.PresetValues(modern,"custom_slot_1").ContainsKey(guide),"selecting old custom slot cannot write game guide");
    Check(svc.SaveCustomSlot(modern,"custom_slot_1","Legacy",Change(guide,"2")).Status=="Saved","save without importing game metadata");
    custom=NnmConfigService.Obj(NnmConfigService.Obj(modern.Profile["slots"])["custom_slot_1"]);
    Check((int)NnmConfigService.Obj(custom["snapshot"])[guide]==0,"custom picture resave preserves archived zero");
    var official=NnmConfigService.Obj(NnmConfigService.Obj(modern.Profile["slots"])["official_balanced"]);
    NnmConfigService.Obj(official["snapshot"])[guide]=1;
    NnmConfigService.Obj(official["overrides"])[guide]=2;
    var balanced=svc.PresetValues(modern,"official_balanced");
    Check(!balanced.ContainsKey(guide)&&svc.Save(modern,balanced).Status=="Saved","official overrides do not edit the game guide");
    official=NnmConfigService.Obj(NnmConfigService.Obj(modern.Profile["slots"])["official_balanced"]);
    Check((int)NnmConfigService.Obj(official["snapshot"])[guide]==2&&!NnmConfigService.Obj(modern.Profile["last_applied"]).ContainsKey(guide)&&File.ReadAllText(archiveIni).Contains("NRPresentGuides=0"),"official archive precedence is independent of last_applied and INI");
    Check(Field(d,"NRFrameGenerationInput").Maximum==4&&Field(d,"NRFrameGenerationInput").Default=="0"
          &&Field(d,"NRNativeDlaa").Scope=="quality"&&!d.UnifiedScene,"2.3 retains its original FG and quality contract");
    if(a.Length>1)CheckUnified(root,exe,a[1]);
    Console.WriteLine("PASS TOTAL "+count);
 }
 static void CheckUnified(string root,string exe,string version){
    var svc=new NnmConfigService(Path.Combine(root,"scene-state"),Path.Combine(root,"scene-profiles"));
    var ini=Path.Combine(root,"scene.ini");var file=Path.Combine(root,"scene.nrnexus.json");
    const string feed="NRSceneFeed",sr="NRUnifiedDLSSSR",mode="NRDLSSSRMode",input="NRFrameGenerationInput";
    const string old="NRNativeDlaa",estimation="NRTemporalGuideEstimation";
    var json=new JavaScriptSerializer();
    Func<NnmConfigDocument> open=()=>svc.Open(exe,version,ini);
    Func<NnmConfigDocument,string,Dictionary<string,object>,Dictionary<string,string>> import=(doc,scope,settings)=>{
        File.WriteAllText(file,json.Serialize(new Dictionary<string,object>{{"format","nr-nexus-preset"},{"schema_version",1},{"scope",scope},{"settings",settings}}));
        return svc.ImportPreset(doc,file);
    };
    File.WriteAllText(ini,"[RenoDX.DLSS5]\n");
    var d=open();
    Check(d.UnifiedScene&&Field(d,feed).Value=="1"&&Field(d,sr).Kind=="boolean"&&Field(d,mode).Value=="0"
        &&Field(d,mode).Choices["6"].Contains("DLAA")&&Field(d,"NRDLSSSRQuality").Choices["0"]!=Field(d,mode).Choices["0"],"scene defaults and independent ratio editor");
    Check(Field(d,input).Value=="5"&&Field(d,input).Choices.Count==6&&Field(d,input).Maximum==5,"Auto is a request distinct from the five sources");
    foreach(var key in new[]{"NRScenePictureLayers","NRSceneInterfaceStands"}){
        var field=Field(d,key);
        Check(field.Kind=="boolean" && field.Value=="0" && field.SlotManaged,"opt-in scene refinement "+key);
        var patch=import(d,"full",new Dictionary<string,object>{{key,true}});
        Check(patch[key]=="1"&&!patch.ContainsKey(feed),"explicit scene refinement preserves discovery "+key);
    }
    Check(Field(d,"NRMotionEstimator").Choices["1"]=="NVIDIA Optical Flow"&&Field(d,"NRMotionEstimator").Choices["0"]=="AMD FidelityFX"
        &&Field(d,"NRDLSSSRPreset").Choices["13"]=="M"&&Field(d,"NRDLSSSRPreset").Choices["11"]=="K","shared provider and preset names keep runtime IDs");
    Check(Field(d,"NRHookPoint").Choices["0"]=="After SR"&&Field(d,"NRHookPoint").Choices["1"]=="Before SR"
        &&Field(d,"NRPass2Stage").Choices["2"]=="After SR"&&Field(d,"NRPass4Stage").Choices["3"]=="Present","hook and multipass retain distinct numeric domains");
    var fgSwitch=Field(d,"NRIndependentFG");
    Check(NnmConfigService.FgSwitch(d,fgSwitch)&&NnmConfigService.SwitchOn(d,fgSwitch,"2")
        &&NnmConfigService.SwitchOn(d,fgSwitch,"1")&&!NnmConfigService.SwitchOn(d,fgSwitch,"0")
        &&!NnmConfigService.SwitchOn(d,Field(d,feed),"2"),"one FG checkbox accepts both enabled legacy integers and preserves Off");
    Check(!d.Fields.Any(f=>new[]{old,estimation,"NRSceneTAA","NRSceneMotionPolicy"}.Contains(f.Key))&&d.Fields.Count(f=>d.SingleProfiles?f.SharedMotion:f.SlotArchive)==10,"retired controls absent and motion parameters shared");
    svc.ExportPreset(d,file,"full");
    Check(!File.ReadAllText(file).Contains(input)&&!File.ReadAllText(file).Contains("NRPresentGuides"),"no invented source or legacy value in Full");
    Check(new[]{feed,sr,mode,input}.All(k=>NnmConfigService.ExplicitChoice(d,Field(d,k))),"explicit default choices survive preview");
    Check(svc.Save(d,Change("NRIntensity","0.5")).Status=="Saved"&&!File.ReadAllText(ini).Contains(input),"unrelated save leaves Auto implicit");
    Check(svc.Save(d,new Dictionary<string,string>{{feed,"1"},{mode,"0"},{input,"5"}}).Status=="Saved"&&open().Baseline[input]=="5"&&open().Baseline[feed]=="1"&&open().Baseline[mode]=="0","explicit defaults persist");
    foreach(var n in Enumerable.Range(0,5))Check(svc.Save(d,Change(input,n.ToString())).Status=="Saved"&&open().Baseline[input]==n.ToString(),"historical source "+n);
    Check(svc.Save(d,Change(input,"6")).Status=="Error"&&svc.Save(d,Change(mode,"8")).Status=="Error","reject undefined requests");
    const string effective="[RenoDX.DLSS5]\nNRNativeDlaa=1\nNRTemporalGuideEstimation=1\nNRUnifiedDLSSSR=0\nNRDLSSSRQuality=3\n";
    foreach(var marker in new[]{"NRSceneFeed=0\n","NRSceneFeed=1\n","NRDLSSSRMode=0\n","NRDLSSSRMode=2\n"}){
        File.WriteAllText(ini,effective+marker);Check(!open().LegacyDlaa,"explicit marker stops migration "+marker.Trim());
    }
    File.WriteAllText(ini,effective.Replace("Estimation=1","Estimation=0"));
    Check(!open().LegacyDlaa,"dormant legacy request stays dormant");
    const string unified="NRDLSSSRUnifiedRatio",globalScale="NRDLSSSRGlobalRatio",native="NRDLSSSRRatioNativeAA";
    const string reduced="NRDLSSSRUnifiedRatio=1\nNRDLSSSRGlobalRatio=5000\nNRDLSSSRRatioNativeAA=7500\n";
    File.WriteAllText(ini,effective+reduced);d=open();
    Check(Field(d,sr).Value=="1"&&Field(d,mode).Value=="0"&&Field(d,unified).Value=="0"
        &&File.ReadAllText(ini)==effective+reduced,"preview standalone DLAA with both scales reduced without writing");
    Check(svc.Save(d,Change(feed,"1")).Status=="Saved","save projected scene controls");
    var projected=open();
    Check(projected.Baseline[unified]=="0"&&projected.Baseline[mode]=="0"&&projected.Baseline[globalScale]=="5000"
        &&projected.Baseline[native]=="7500","both scale values survive the scope change");
    File.WriteAllText(ini,effective.Replace("NRUnifiedDLSSSR=0","NRUnifiedDLSSSR=1")+reduced);d=open();
    Check(Field(d,mode).Value=="0"&&Field(d,unified).Value=="1"&&Field(d,globalScale).Value=="5000",
          "enabled SR keeps its global ratio and game target");
    Check(!import(d,"full",new Dictionary<string,object>{{old,1}}).Any(),
          "a sparse legacy Full does not retarget local SR");
    File.WriteAllText(ini,effective+reduced);d=open();
    File.AppendAllText(ini,"NRDLSSSRMode=2\n");
    Check(svc.Save(d,Change(feed,"1")).Status=="Conflict"&&open().Baseline[mode]=="2",
          "a concurrent player edit survives a pending migration");
    File.WriteAllText(ini,effective);d=open();
    Check(d.LegacyDlaa&&Field(d,sr).Value=="1"&&Field(d,mode).Value=="6"&&Field(d,"NRDLSSSRQuality").Value=="3"&&File.ReadAllText(ini)==effective,"project legacy DLAA without writing");
    Check(svc.Save(d,Change(sr,"0")).Status=="Saved"&&!open().LegacyDlaa&&Field(open(),sr).Value=="0","explicit SR off survives restart");
    var backup=new Dictionary<string,object>{{old,1}};
    Check(!import(d,"quality",backup).Any()&&!import(d,"quality-multipass",backup).Any(),"old Slot files cannot enable SR");
    Check(import(d,"full",backup)[mode]=="6","old Full may use the original local estimation setting");
    var full=new Dictionary<string,object>{{old,1},{estimation,true},{sr,false},{unified,true},{globalScale,5000},{native,7500}};
    var migrated=import(d,"full",full);
    Check(migrated[sr]=="1"&&migrated[mode]=="0"&&migrated[unified]=="0"&&migrated[globalScale]=="5000"&&migrated[native]=="7500",
          "Full imports preserve the two ratio numbers while allowing Present DLAA");
    full[sr]=true;
    Check(import(d,"full",full)[unified]=="1"&&import(d,"full",full)[mode]=="0","Full keeps active SR settings");
    full[sr]=false;full[globalScale]=10000;
    Check(import(d,"full",full)[mode]=="6"&&import(d,"full",full)[unified]=="1","a native global scale remains selected");
    backup[estimation]=false;
    Check(!import(d,"full",backup).Any(),"explicit old off overrides inherited estimation");
    backup[estimation]=true;backup[mode]=0;
    Check(import(d,"full",backup).Count==1&&import(d,"full",backup)[mode]=="0","Full explicit follow-game prevents migration");
    if(d.SingleProfiles){
        var maskIni=Path.Combine(root,"manager-mask-type.ini");
        File.WriteAllText(maskIni,"[ADDON]\nAddonPath=Game");
        var maskDoc=svc.Open(exe,version,maskIni);
        var maskRequest=svc.PresetValues(maskDoc,"official_lite");
        maskRequest["NRIntensity"]="0.9";
        maskRequest["NRPass2ControlMaskFollowPass1"]="0";
        Check(Enumerable.Range(2,3).All(pass=>Field(maskDoc,"NRPass"+pass+"ControlMaskFollowPass1").Kind=="boolean"),
            "current PassControlMask actual member type is boolean in the Manager contract");
        Check(svc.Save(maskDoc,maskRequest).Status=="Saved","save one official selection with explicit model strength");
        var maskProfile=maskDoc.Profile;
        var maskLast=NnmConfigService.Obj(maskProfile["last_applied"]);
        var maskSlot=NnmConfigService.Obj(NnmConfigService.Obj(maskProfile["slots"])["official_lite"]);
        var maskOverrides=NnmConfigService.Obj(maskSlot["overrides"]);
        Check(Math.Abs(Convert.ToDouble(maskLast["NRIntensity"])-0.9)<0.00001
            &&Math.Abs(Convert.ToDouble(maskOverrides["NRIntensity"])-0.9)<0.00001
            &&Object.Equals(maskLast["NRPass2ControlMaskFollowPass1"],false)
            &&Object.Equals(maskLast["NRPass3ControlMaskFollowPass1"],true)
            &&Object.Equals(maskLast["NRPass4ControlMaskFollowPass1"],true)
            &&File.ReadAllText(maskIni).Contains("NRIntensity=0.9")
            &&File.ReadAllLines(maskIni).Count(line=>line=="[RenoDX.DLSS5]")==1
            &&File.ReadAllText(maskIni).Contains("[ADDON]\nAddonPath=Game"),
            "official explicit strength and all three real mask booleans serialize with exact current semantics");
        // Reopen a file produced by the earlier Manager preview. The next
        // profile save preserves existing selections and restores actual types.
        var malformed=NnmConfigService.Obj(maskSlot["snapshot"]);
        malformed["NRPass2ControlMaskFollowPass1"]=0;
        malformed["NRPass3ControlMaskFollowPass1"]=1;
        maskLast["NRPass4ControlMaskFollowPass1"]=1;
        File.WriteAllText(maskDoc.ProfilePath,json.Serialize(maskProfile),new UTF8Encoding(false));
        maskDoc=svc.Open(exe,version,maskIni);
        Check(svc.Save(maskDoc,svc.PresetValues(maskDoc,"official_lite")).Status=="Saved","repair known earlier preview mask types on explicit save");
        maskSlot=NnmConfigService.Obj(NnmConfigService.Obj(maskDoc.Profile["slots"])["official_lite"]);
        Check(Object.Equals(NnmConfigService.Obj(maskSlot["snapshot"])["NRPass2ControlMaskFollowPass1"],false)
            &&Object.Equals(NnmConfigService.Obj(maskSlot["snapshot"])["NRPass3ControlMaskFollowPass1"],true)
            &&Math.Abs(Convert.ToDouble(NnmConfigService.Obj(maskDoc.Profile["last_applied"])["NRIntensity"])-0.9)<0.00001,
            "historical numeric mask snapshot repaired while explicit strength survives");
        Console.WriteLine("MANAGER_STRICT_PROFILE "+maskDoc.ProfilePath);
        TestRestoreAdapters(svc,exe,version,root);
        if(d.Fields.Any(f=>f.Key=="UiGamepadMenuChord")){
            var modernIni=Path.Combine(root,"uiux-native.ini");
            File.WriteAllText(modernIni,"[RenoDX.DLSS5]\n");
            var modern=svc.Open(exe,version,modernIni);
            var theme=Field(modern,"UiTheme");
            Check(theme.Choices.Keys.All(x=>!x.StartsWith("candidate_",StringComparison.Ordinal)),
                "installer theme choices include only actual public runtime themes");
            if(theme.Choices.ContainsKey("obsidian")){
                var publicThemes=new[]{"cyber_neon","nexus_dark","fluent_light","midnight_oled","neon_violet",
                    "tactical_amber","aurora_glass","obsidian"};
                Check(theme.Choices.Count==8&&publicThemes.All(theme.Choices.ContainsKey)&&theme.Choices["obsidian"]=="Obsidian",
                    "all eight real public themes, including Obsidian, share the installed contract");
                Check(svc.Save(modern,Change(theme.Key,"obsidian")).Status=="Saved"&&
                    Field(svc.Open(exe,version,modernIni),theme.Key).Value=="obsidian","Obsidian persists through the shared config service");
                modern=svc.Open(exe,version,modernIni);
            }
            var fullscreen=Field(modern,"NRFullscreenMode");
            Check(fullscreen.Availability=="Available"&&fullscreen.Owner=="runtime"&&fullscreen.Value=="2"&&fullscreen.Choices["2"]=="Auto"&&!fullscreen.Explicit,"current native missing fullscreen means Auto, not an explicit write");
            foreach(var fullMode in new[]{"0","1","2"}){
                Check(svc.Save(modern,Change("NRFullscreenMode",fullMode)).Status=="Saved"&&Field(svc.Open(exe,version,modernIni),"NRFullscreenMode").Value==fullMode,"current native fullscreen round trip "+fullMode);
            }
            var chord=Field(modern,"UiGamepadMenuChord");
            bool triggerChords=chord.Maximum>65535;
            bool extendedChords=chord.ControllerButtons.ContainsKey(0x40000);
            bool cChords=chord.ControllerButtons.ContainsKey(0x800);
            bool joycon=Field(modern,"UiGamepadIcons").Maximum>=4;
            bool ps4=Field(modern,"UiGamepadIcons").Maximum>=5;
            bool switch2=Field(modern,"UiGamepadIcons").Maximum>=6;
            int allowedMask=extendedChords?(cChords?0xFFFBFF:0xFFF3FF):triggerChords?0x3F3FF:0xF3FF;
            Check(chord.Value=="48"&&chord.BindingKind=="controller"&&chord.MinimumButtons==2&&chord.ControllerButtons.Count==(extendedChords?(cChords?23:22):triggerChords?16:14)
                &&chord.ControllerButtons.Keys.Aggregate(0,(a,b)=>a|b)==allowedMask&&chord.ControllerButtons[16][1]=="Menu"&&chord.ControllerButtons[32][2]==(ps4?"Create":joycon?"Share / Create":"Share")
                &&chord.ControllerButtons[0x1000][2]=="Cross","actual controller default, allowed bits, and style labels");
            if(triggerChords){
                var lt=ps4?new[]{"LT","LT","L2","ZL","ZL","L2"}:joycon?new[]{"LT","LT","L2","ZL","ZL"}:new[]{"LT","LT","L2","ZL"};
                var rt=ps4?new[]{"RT","RT","R2","ZR","ZR","R2"}:joycon?new[]{"RT","RT","R2","ZR","ZR"}:new[]{"RT","RT","R2","ZR"};
                Check(chord.ControllerButtons[0x10000].SequenceEqual(switch2?lt.Concat(new[]{"ZL"}):lt)
                    &&chord.ControllerButtons[0x20000].SequenceEqual(switch2?rt.Concat(new[]{"ZR"}):rt),"actual analog trigger chord icon names");
            }
            if(ps4)Check(Field(modern,"UiGamepadIcons").Choices["5"]=="PlayStation 4"&&chord.ControllerButtons[32][5]=="Share"
                &&svc.Save(modern,Change("UiGamepadIcons","5")).Status=="Saved"&&Field(svc.Open(exe,version,modernIni),"UiGamepadIcons").Value=="5",
                "PS4 and PS5 utility buttons share the same physical input with distinct labels");
            if(d.Fields.Any(f=>f.Key=="UiGamepadGlyphTheme")){
                var glyph=Field(modern,"UiGamepadGlyphTheme");
                Check(glyph.Value=="0"&&!glyph.Explicit&&!glyph.SlotManaged&&glyph.Choices["0"]=="Kenney"&&glyph.Choices["1"]=="Nexus hand-drawn", "original Kenney default and Nexus alternative are global appearance only");
                Check(svc.Save(modern,Change(glyph.Key,"1")).Status=="Saved"&&Field(svc.Open(exe,version,modernIni),glyph.Key).Value=="1", "alternative controller appearance round-trips");
            }
            if(joycon)Check(Field(modern,"UiGamepadIcons").Choices["4"]=="Joy-Con"&&chord.ControllerButtons[0x1000][4]=="B"
                &&svc.Save(modern,Change("UiGamepadIcons","4")).Status=="Saved"&&Field(svc.Open(exe,version,modernIni),"UiGamepadIcons").Value=="4",
                "Joy-Con display style uses real supported Nintendo-mapped physical inputs");
            if(switch2){
                Check(cChords&&Field(modern,"UiGamepadIcons").Choices["6"]=="Switch 2 Pro"&&
                    chord.ControllerButtons[0x800][6]=="C"&&chord.ControllerButtons[0x1000][6]=="B",
                    "the supported Switch 2 Pro layout preserves its actual C and mapped face-button identities");
                Check(svc.Save(modern,Change("UiGamepadIcons","6")).Status=="Saved"&&
                    Field(svc.Open(exe,version,modernIni),"UiGamepadIcons").Value=="6","Switch 2 Pro manual style round-trips");
            }
            var validChords=new[]{0,48,0x300,0x3000,0xC000,0xF3FF}.Concat(triggerChords?new[]{0x30000,0x11000,0x20200,0x3F3FF}:new int[0])
                .Concat(extendedChords?new[]{0x40001,0x400000|0x2000,0x800000|0x200,0xFFF3FF}:new int[0])
                .Concat(cChords?new[]{0x820,allowedMask}:new int[0]);
            if(extendedChords)Check(chord.ControllerButtons[0x40000][1]=="PL1"&&chord.ControllerButtons[0x200000][1]=="PR2"&&chord.ControllerButtons[0x400000][3]=="Home",
                "GameInput paddles and system buttons retain their independently mapped labels");
            foreach(var buttons in validChords){
                Check(NnmConfigService.IsControllerChordValid(chord,buttons)&&svc.Save(modern,Change(chord.Key,buttons.ToString())).Status=="Saved"
                    &&Field(svc.Open(exe,version,modernIni),chord.Key).Value==buttons.ToString(),"valid controller chord saves "+buttons);
            }
            foreach(var buttons in new[]{1,16,0x400,0x800,0xC00,0x8000,0x10000,0x20000,0x401,0x01000001,extendedChords?0x40000:0x40001}){
                Check(!NnmConfigService.IsControllerChordValid(chord,buttons)&&svc.Save(modern,Change(chord.Key,buttons.ToString())).Status=="Error","invalid controller chord rejected "+buttons);
            }
            if(d.Fields.Any(f=>f.Key=="UiGamepadNrChord")){
                string[] actions={"Nr","Screenshot","Official","Custom","Monitor","MonitorMode","Fg"};
                var changes=new Dictionary<string,string>();
                int[] bindings={0x11000,0x20200,0x0300,0x3000,0xC000,0xC0,0x30000};
                for(int i=0;i<actions.Length;i++){
                    var action=Field(modern,"UiGamepad"+actions[i]+"Chord");
                    Check(action.Value=="0"&&!action.Explicit&&action.BindingKind=="controller"&&action.MinimumButtons==2
                        &&action.ControllerButtons.Count==chord.ControllerButtons.Count&&!action.SlotManaged,"new controller action is independently optional: "+action.Key);
                    changes[action.Key]=bindings[i].ToString();
                }
                Check(svc.Save(modern,changes).Status=="Saved","all optional controller actions save in one edit");
                modern=svc.Open(exe,version,modernIni);
                Check(changes.All(pair=>Field(modern,pair.Key).Value==pair.Value),"optional controller actions round-trip without changing keyboard bindings");
                if(d.Fields.Any(f=>f.Key=="UiGamepadSwapConfirmBack")){
                    var swap=Field(modern,"UiGamepadSwapConfirmBack");
                    Check(swap.Value=="0"&&!swap.Explicit&&!swap.SlotManaged,"old settings keep default menu confirm/back");
                    Check(svc.Save(modern,Change(swap.Key,"1")).Status=="Saved"&&Field(svc.Open(exe,version,modernIni),swap.Key).Value=="1",
                        "swapped menu face buttons round-trip independently");
                }
                var controllerPreset=svc.PresetValues(modern,"official_balanced");
                Check(changes.Keys.All(k=>!controllerPreset.ContainsKey(k)),"official profile does not replace independent controller actions");
            }
            var newSettings=new Dictionary<string,string>{{"UiFloatingMenuKey","379"},{"UiGamepadIcons","2"},{"UiAnimations","0"},
                {"NRReflexBoost","1"},{"NRScenePictureLayers","1"},{"NRSceneInterfaceStands","1"}};
            Check(svc.Save(modern,newSettings).Status=="Saved","save current UI, Boost and scene feature requests");
            modern=svc.Open(exe,version,modernIni);
            Check(newSettings.All(pair=>Field(modern,pair.Key).Value==pair.Value),"read actual current UI, Boost and scene requests back");
            Check(!Field(modern,"NRReflexBoost").SlotManaged&&!Field(modern,"UiAnimations").SlotManaged&&Field(modern,"NRScenePictureLayers").SlotManaged&&Field(modern,"NRSceneInterfaceStands").SlotManaged,"actual non-Slot UI/Boost and managed Scene ownership");
            var portable=Path.Combine(root,"uiux-portable.nrnexus.json");
            svc.ExportPreset(modern,portable,"full");
            var portableSettings=NnmConfigService.Obj(NnmConfigService.Obj(new JavaScriptSerializer().DeserializeObject(File.ReadAllText(portable)))["settings"]);
            var triggerPortable=Path.Combine(root,"uiux-trigger-portable.nrnexus.json");
            if(triggerChords)File.Copy(portable,triggerPortable);
            Check(!portableSettings.ContainsKey("NRReflexBoost")&&!portableSettings.ContainsKey("NRFullscreenMode")&&portableSettings.ContainsKey("UiAnimations")&&portableSettings.ContainsKey("UiGamepadMenuChord"),"Full preset follows runtime sharing scope, not local-only settings");
            File.WriteAllText(portable,"{\"format\":\"nr-nexus-preset\",\"schema_version\":1,\"scope\":\"full\",\"settings\":{\"NRReflexBoost\":false,\"NRFullscreenMode\":0,\"UiAnimations\":true,\"Bridge.Enabled\":false}}");
            var importedUi=svc.ImportPreset(modern,portable);
            Check(importedUi.Count==1&&importedUi["UiAnimations"]=="1"&&!modern.ImportedUnknown.ContainsKey("Bridge.Enabled"),"local-only keys stay out of imported shared presets");
            if(triggerChords){
                var portableChord=extendedChords?allowedMask:0x3F3FF;
                Check(Convert.ToInt32(portableSettings[chord.Key])==portableChord,"portable Full preserves the actual available chord bits");
                Check(svc.Save(modern,Change(chord.Key,"48")).Status=="Saved","legacy default remains writable");
                modern=svc.Open(exe,version,modernIni);
                var triggerRestore=svc.ImportPreset(modern,triggerPortable);
                Check(triggerRestore.ContainsKey(chord.Key)&&triggerRestore[chord.Key]==portableChord.ToString()
                    &&svc.Save(modern,triggerRestore).Status=="Saved"
                    &&Field(svc.Open(exe,version,modernIni),chord.Key).Value==portableChord.ToString(),"portable proxy round trip retains analog trigger and available expanded chord bits");
                modern=svc.Open(exe,version,modernIni);
            }
            var recipe=svc.PresetValues(modern,"official_balanced");
            Check(!recipe.ContainsKey("UiAnimations")&&!recipe.ContainsKey("UiGamepadMenuChord")&&!recipe.ContainsKey("NRReflexBoost"),"official slot leaves independent UI and Boost untouched");
            Check(svc.Save(modern,recipe).Status=="Saved"&&Field(svc.Open(exe,version,modernIni),"NRReflexBoost").Value=="1","profile apply retains private Boost intent");
            var uiBridge=Path.Combine(root,"uiux-bridge");Directory.CreateDirectory(uiBridge);
            var uiExe=Path.Combine(uiBridge,"source.exe");File.WriteAllBytes(uiExe,new byte[]{1});
            var uiSource=Path.Combine(uiBridge,"ReShade.ini");File.WriteAllText(uiSource,"[RenoDX.DLSS5]\nNRFullscreenMode=0\n");
            var uiCarrierDir=Path.Combine(uiBridge,"NR-Nexus-Carrier");Directory.CreateDirectory(uiCarrierDir);
            File.WriteAllBytes(Path.Combine(uiCarrierDir,"nexus-carrier.exe"),new byte[]{1});
            var uiCarrier=Path.Combine(uiCarrierDir,"ReShade.ini");File.WriteAllText(uiCarrier,"[RenoDX.DLSS5]\n");
            var incomplete=svc.Open(uiExe,version,null,null,uiCarrier);
            Check(Field(incomplete,"NRFullscreenMode").Availability=="NotApplicable"&&svc.Save(incomplete,Change("NRFullscreenMode","1")).Status=="Error","Bridge fullscreen cannot redirect a missing source owner into Carrier");
            var bridge=svc.Open(uiExe,version,null,uiSource,uiCarrier);
            Check(Field(bridge,"NRFullscreenMode").Owner=="source"&&Field(bridge,"NRFullscreenMode").Value=="0","historical Bridge explicit Follow unchanged");
            Check(svc.Save(bridge,new Dictionary<string,string>{{"NRFullscreenMode","2"},{"UiAnimations","0"},{"UiGamepadMenuChord","12288"},{"NRReflexBoost","1"}}).Status=="Saved","Bridge Auto and runtime UI/Boost settings save together");
            Check(File.ReadAllText(uiSource).Contains("NRFullscreenMode=2")&&!File.ReadAllText(uiSource).Contains("UiAnimations")
                &&!File.ReadAllText(uiCarrier).Contains("NRFullscreenMode")&&File.ReadAllText(uiCarrier).Contains("UiGamepadMenuChord=12288")
                &&File.ReadAllText(uiCarrier).Contains("NRReflexBoost=1"),"Bridge source and Carrier ownership remain separate");
        }
        Check(d.Presets.Count==6&&!d.Presets.Any(p=>p.Id.StartsWith("pipeline_")||p.Id=="restore_sources"),"single profile set");
        Check(Field(d,"NRDLSSSRPreset").Choices["100"]=="Recommended"&&Field(d,"NRDLSSSRPreset").Choices["0"]=="Auto","preserve Auto and add Recommended");
        var draft=svc.Open(exe,version,null);
        Check(draft.RequestedPreset==null&&Field(draft,sr).Value=="1"&&!Field(draft,sr).Explicit,"new draft recommendation does not stage a profile");
        var outputMethod=Field(draft,"NRIndependentFGBackend");
        var streamModel=Field(draft,"NRDLSSMFGModel");
        Check(Field(draft,input).Choices[Field(draft,input).Value]=="Auto"
            &&outputMethod.Value=="3"&&outputMethod.Choices["3"]=="NVIDIA Streamline"
            &&streamModel.Value=="1"&&streamModel.Choices["1"]=="XeSS-FG"
            &&!outputMethod.Explicit&&!streamModel.Explicit,"draft separates Auto input, Streamline output and implicit XeSS-FG");
        Check(streamModel.Choices["0"]=="DLSS-G"&&streamModel.Choices["2"]=="NVIDIA VFG"
            &&streamModel.Choices["3"]=="Frayxel-FG","algorithm IDs are independent of display order");
        Check(Field(draft,input).Group=="FG input (advanced)"&&Field(draft,"NRIndependentFG").Group=="Frame generation"
            &&Field(draft,"NRAutoFgFallback").Choices["0"]=="Off"&&Field(draft,"NRAutoFgFallback").Kind=="integer",
            "advanced entry override is separate from FG output and NR fallback");
        Check(Field(draft,"NRPreset").Choices["0"]=="Auto"&&!Field(draft,"NRPreset").Choices.ContainsKey("3")
            &&Field(draft,"NRAmdAnalysisSize").Choices["3"]=="Fixed width"&&Field(draft,"NRNvofAnalysisSize").Choices["4"]=="Fixed width"
            &&Field(draft,"NRDepthMode").Choices["2"]=="Force inverted depth","main model, provider sizing and depth domains");
        for(int pass=2;pass<=4;pass++){
            var prefix="NRPass"+pass;
            Check(Field(draft,prefix+"Preset").Stage==pass&&Field(draft,prefix+"Preset").Choices["0"]=="Inherit Main Model"
                &&Field(draft,prefix+"ResolutionMode").Choices["2"]=="Fixed scale"&&Field(draft,prefix+"ResolutionScale").Choices.Count==0,
                "pass identity, inheritance and free scale "+pass);
        }
        const string strategyKey="NRAdaptiveResourceStrategy";
        var strategyIni=Path.Combine(root,"strategy-v4.ini");
        File.WriteAllText(strategyIni,"[RenoDX.DLSS5]\nNRAdaptiveResourceStrategy=2\n");
        var strategyDoc=svc.Open(exe,version,strategyIni);
        Check(svc.SaveCustomSlot(strategyDoc,"custom_slot_1","Legacy").Status=="Saved","create a local profile with a strategy extension");
        var legacyManifest=NnmConfigService.Obj(json.DeserializeObject(File.ReadAllText(strategyDoc.ProfilePath)));
        var legacySlots=NnmConfigService.Obj(legacyManifest["slots"]);
        var olderSlot=NnmConfigService.Obj(legacySlots["custom_slot_1"]);
        olderSlot["template_version"]=4;
        olderSlot["snapshot"]=new Dictionary<string,object>{{"NRIntensity",.5},{"NRAdaptiveLimitedResidency",1}};
        var latestSlot=NnmConfigService.Obj(legacySlots["custom_slot_2"]);
        latestSlot["populated"]=true;latestSlot["template_version"]=5;
        latestSlot["snapshot"]=new Dictionary<string,object>{{"NRIntensity",.75}};
        legacyManifest["selected"]="custom_slot_1";
        legacyManifest["last_applied"]=new Dictionary<string,object>{{"NRIntensity",.5}};
        // An older writer changed the manifest without updating its strategy extension.
        File.WriteAllText(strategyDoc.ProfilePath,json.Serialize(legacyManifest),new UTF8Encoding(false));
        var strategyBytes=File.ReadAllBytes(strategyDoc.ProfilePath);
        strategyDoc=svc.Open(exe,version,strategyIni);
        var currentSlot=svc.PresetValues(strategyDoc,"custom_slot_2");
        var oldRequest=svc.PresetValues(strategyDoc,"custom_slot_1");
        Check(!currentSlot.ContainsKey(strategyKey)&&oldRequest[strategyKey]=="0"&&oldRequest["NRAdaptiveLimitedResidency"]=="1"
            &&(int)NnmConfigService.Obj(strategyDoc.Profile["last_applied"])[strategyKey]==0&&Field(strategyDoc,strategyKey).Value=="2"
            &&strategyBytes.SequenceEqual(File.ReadAllBytes(strategyDoc.ProfilePath)),
            "older local snapshots restore preparation mode without applying it or expanding a v5 snapshot");
        Check(svc.Save(strategyDoc,oldRequest).Status=="Saved"&&Field(strategyDoc,strategyKey).Value=="0","activate the old preparation mode");
        var savedLegacy=NnmConfigService.Obj(NnmConfigService.Obj(strategyDoc.Profile["slots"])["custom_slot_1"]);
        NnmConfigService.Obj(savedLegacy["snapshot"])[strategyKey]=3;
        Check(svc.RenameCustomSlot(strategyDoc,"custom_slot_1","Renamed").Status=="Saved"
            &&svc.PresetValues(svc.Open(exe,version,strategyIni),"custom_slot_1")[strategyKey]=="3","a matching extension wins over the legacy fallback");
        var isolated=open();
        Check(d.Presets.Select(p=>p.RecommendedMode).SequenceEqual(new string[]{"2","3","3",null,null,null}),"offline SR hints stay separate from the requested mode");
        var sizeIni=Path.Combine(root,"size-preview.ini");
        File.WriteAllText(sizeIni,"[RenoDX.DLSS5]\nConfigVersion=9\n");
        var sizeDoc=svc.Open(exe,version,sizeIni);
        var sizing=new Dictionary<string,string>();
        Func<string> sizeChoice=()=>NnmConfigService.SrSizeChoice(sizeDoc,f=>sizing.ContainsKey(f.Key)?sizing[f.Key]:f.Value);
        Check(sizeChoice()=="0","missing ratios follow the game in an existing configuration");
        sizing[mode]="3";sizing[unified]="0";sizing[globalScale]="6500";sizing[native]="0";
        Check(sizeChoice()=="3","zero per-mode ratios ignore a dormant global ratio and keep the requested mode");
        sizing[native]="10000";
        Check(sizeChoice()=="inherited","explicit native-scale per-mode ratio appears in preview");
        sizing[unified]="1";
        Check(sizeChoice()=="percent"&&sizing[mode]=="3","a legacy global percentage wins without rewriting its stored mode");
        sizing[globalScale]="0";
        Check(sizeChoice()=="3","unified zero ignores dormant per-mode overrides");
        sizing[unified]="0";sizing[native]="0";sizing[mode]="0";
        Check(sizeChoice()=="0"&&File.ReadAllText(sizeIni)=="[RenoDX.DLSS5]\nConfigVersion=9\n","clearing the final per-mode override restores automatic preview without writing");
        var rateIni=Path.Combine(root,"rate.ini");
        Func<string,IDictionary<string,object>> rateBackup=raw=>{
            File.WriteAllText(rateIni,"[RenoDX.DLSS5]\n"+raw);
            svc.ExportPreset(svc.Open(exe,version,rateIni),file,"full");
            return NnmConfigService.Obj(NnmConfigService.Obj(json.DeserializeObject(File.ReadAllText(file)))["settings"]);
        };
        var storedPass=rateBackup("NRPreset=3\nNRPasses=1\nNRAdaptiveEnabled=1\nNRPass3ResolutionMode=2\nNRPass3ResolutionScale=0.613\nNRFrameGenerationInput=0\nNRAutoFgFallback=1\n");
        Check((int)storedPass["NRPreset"]==3&&(int)storedPass["NRPass3ResolutionMode"]==2&&Convert.ToDouble(storedPass["NRPass3ResolutionScale"])==0.613
            &&(int)storedPass[input]==0&&(int)storedPass["NRAutoFgFallback"]==1,"Full keeps legacy model, inactive pass scale under adaptive resolution and explicit FG values");
        var maxima=Field(draft,"NRDLSSMFGDynamicMaximum").Choices;
        Check(maxima["0"]=="Auto"&&!maxima.ContainsKey("1")&&maxima["6"]=="6x"
            &&Field(draft,"NRDLSSMFGDynamic").Choices["0"]=="Off"&&Field(draft,"NRDLSSMFGMultiplier").Choices["3"]=="3x"
            &&Field(draft,"NRIndependentXeFGFrames").Choices["1"]=="1 (2x)"&&Field(draft,"NRIndependentVFGMultiplier").Choices["8"]=="8x",
            "Streamline, generated-frame counts and multipliers keep distinct numeric domains");
        Check(Field(draft,"NRStreamlineLimiter").Choices["0"]=="NVIDIA Reflex"&&Field(draft,"NRStreamlineLimiter").Choices["1"]=="NVIDIA driver"
            &&Field(draft,"NRPresentMVecUnits").Choices["1"]=="UV"&&Field(draft,"NRPresentMVecUnits").Choices["2"]=="px"
            &&new[]{"NRDLSSMFGDynamicTarget","NRStreamlineLimitFps","NRIndependentFGDynamicTargetFps","NRIndependentFGOutputFps","NRIndependentXeLLOutputFps"}
                .All(key=>Field(draft,key).Choices.Count==0),"limiter names and motion units leave exact FPS editable");
        rateBackup("NRFrameGenerationInput=4\nNRStreamlineLimiter=0\nNRStreamlineLimitFps=137\nNRDLSSMFGDynamic=0\nNRDLSSMFGDynamicMaximum=0\nNRDLSSMFGDynamicTarget=143\nNRPresentMVecUnits=2\n");
        var savedRates=svc.ImportPreset(svc.Open(exe,version,rateIni),file);
        Check(savedRates[input]=="4"&&savedRates["NRStreamlineLimiter"]=="0"&&savedRates["NRStreamlineLimitFps"]=="137"
            &&savedRates["NRDLSSMFGDynamic"]=="0"&&savedRates["NRDLSSMFGDynamicMaximum"]=="0"&&savedRates["NRDLSSMFGDynamicTarget"]=="143"
            &&savedRates["NRPresentMVecUnits"]=="2","manual input, explicit zeros, dormant exact target and pixel units survive Full");
        var implicitRate=rateBackup("");
        Check(!new[]{"NRIndependentFG",input,"NRIndependentFGBackend","NRDLSSMFGModel","NRStreamlineLimiter","NRStreamlineLimitFps",
            "NRDLSSMFGMultiplier","NRDLSSMFGDynamic","NRDLSSMFGDynamicTarget","NRDLSSMFGDynamicMaximum"}.Any(implicitRate.ContainsKey),"Full leaves implicit route and MFG rate absent");
        var localRates=new[]{"NRIndependentXeFGFrames","NRIndependentXeFGDynamic","NRIndependentXeFGDynamicMaxMultiplier",
            "NRIndependentVFGMultiplier","NRIndependentVFGDynamic","NRIndependentVFGDynamicMaxMultiplier","NRIndependentFGDynamicTargetFps"};
        var autoRestore=svc.ImportPreset(svc.Open(exe,version,rateIni),file);
        Check(!localRates.Any(implicitRate.ContainsKey)&&!localRates.Any(autoRestore.ContainsKey)
            &&!autoRestore.ContainsKey("NRDLSSMFGDynamic"),"Full round trip leaves absent local rates and implicit Auto unset");
        var explicitLocal=rateBackup("NRIndependentXeFGDynamic=0\nNRIndependentVFGMultiplier=2\nNRIndependentFGDynamicTargetFps=0\n");
        var localRestore=svc.ImportPreset(svc.Open(exe,version,rateIni),file);
        Check((int)explicitLocal["NRIndependentXeFGDynamic"]==0&&(int)explicitLocal["NRIndependentFGDynamicTargetFps"]==0
            &&localRestore["NRIndependentXeFGDynamic"]=="0"&&localRestore["NRIndependentFGDynamicTargetFps"]=="0"
            &&localRestore["NRIndependentVFGMultiplier"]=="2"&&!localRestore.ContainsKey("NRIndependentXeFGFrames"),
            "Full round trip keeps explicit zero and multiplier without inventing another provider's rate");
        var fixedRate=rateBackup("NRIndependentFG=0\nNRFrameGenerationInput=0\nNRDLSSMFGMultiplier=4\nNRStreamlineLimitFps=0\n");
        Check((int)fixedRate["NRIndependentFG"]==0&&(int)fixedRate[input]==0&&(int)fixedRate["NRDLSSMFGDynamic"]==0
            &&(int)fixedRate["NRDLSSMFGMultiplier"]==4&&(int)fixedRate["NRStreamlineLimitFps"]==0,"Full retains explicit zero and fixed MFG cadence");
        Check((int)rateBackup("NRIndependentXeFGFrames=2\n")["NRDLSSMFGDynamic"]==0
            &&!rateBackup("NRIndependentFGBackend=3\nNRIndependentXeFGFrames=2\n").ContainsKey("NRDLSSMFGDynamic"),"historical local rates versus explicit Streamline backend");
        var legacyRates=import(isolated,"full",new Dictionary<string,object>{{"NRDLSSMFGMultiplier",2},{"NRIndependentXeFGFrames",1},{"NRIndependentVFGMultiplier",2}});
        Check(legacyRates["NRDLSSMFGDynamic"]=="0"&&legacyRates["NRIndependentXeFGDynamic"]=="0"&&legacyRates["NRIndependentVFGDynamic"]=="0","old Full multiplier-only imports mean fixed cadence");
        Check(svc.ResetValues(isolated,"quality").Keys.All(k=>Field(isolated,k).Scope=="quality")&&isolated.RequestedPreset==null,"quality reset cannot select a pipeline");
        var resetIni=Path.Combine(root,"reset-v5.ini");
        File.WriteAllText(resetIni,"[RenoDX.DLSS5]\nNRHdrBackend=2\nNRAdaptiveTargetFPS=119\n");
        var resetDoc=svc.Open(exe,version,resetIni);
        var originalBalanced=svc.PresetValues(resetDoc,"official_balanced");
        Check(svc.Save(resetDoc,originalBalanced).Status=="Saved","create Balanced for reset comparison");
        var editedBalanced=NnmConfigService.Obj(NnmConfigService.Obj(resetDoc.Profile["slots"])["official_balanced"]);
        var slotOverrides=NnmConfigService.Obj(editedBalanced["overrides"]);
        slotOverrides["NRIntensity"]=.375;
        slotOverrides["NRPass2Intensity"]=.625;
        Check(svc.PresetValues(resetDoc,"official_balanced")["NRIntensity"]=="0.375","selection uses personal Balanced edits");
        svc.PresetValues(resetDoc,"official_max");
        var pictureReset=svc.ResetValues(resetDoc,"quality");
        var layersReset=svc.ResetValues(resetDoc,"quality-multipass");
        Check(pictureReset["NRIntensity"]==originalBalanced["NRIntensity"]&&!pictureReset.ContainsKey("NRPass2Intensity")
            &&layersReset["NRPass2Intensity"]==originalBalanced["NRPass2Intensity"]&&resetDoc.RequestedPreset=="official_max"
            &&!layersReset.ContainsKey("NRAdaptiveTargetFPS")&&!layersReset.ContainsKey("NRHdrBackend")
            &&!layersReset.ContainsKey(sr)&&!layersReset.ContainsKey("NRIndependentFG")
            &&svc.PresetValues(resetDoc,"official_balanced")["NRPass2Intensity"]=="0.625",
            "reset reads factory picture values without replacing the selected profile, personal edits or independent preferences");
        foreach(var id in new[]{"official_lite","official_balanced","official_max"}){
            var request=svc.PresetValues(isolated,id);
            Check(request[feed]=="1"&&request[sr]=="1"&&request[mode]=="0"&&request[unified]=="1"&&request[globalScale]=="0"
               &&request["NRDLSSSRPreset"]=="100"&&request["NRIndependentFG"]=="1"&&request[input]=="5"&&request["NeuralUplift"]=="1","official request "+id);
            Check(!new[]{native,"NRAdaptiveTargetFPS","NRStreamlineLimiter","NRVideoSRMode","NRHdrBackend","NRIndependentFGBackend","NRDLSSMFGModel"}.Any(request.ContainsKey),"independent preferences and hardware selections remain unchanged");
        }
        var manualIni=Path.Combine(root,"manual-v5.ini");
        File.WriteAllText(manualIni,"[RenoDX.DLSS5]\nNRDLSSSRRatioNativeAA=5500\nNRIndependentFGBackend=2\nNRAdaptiveTargetFPS=101\n");
        var manualDoc=svc.Open(exe,version,manualIni);
        var editedLite=svc.PresetValues(manualDoc,"official_lite");
        editedLite["NRResolutionScale"]="0.625";editedLite["NRDLSSSRPreset"]="10";editedLite[globalScale]="5000";
        editedLite["NRHdrBackend"]="2";
        Check(svc.Save(manualDoc,editedLite).Status=="Saved","save edited Lite from the Manager preview");
        var manualSlot=NnmConfigService.Obj(NnmConfigService.Obj(manualDoc.Profile["slots"])["official_lite"]);
        var manualOverrides=NnmConfigService.Obj(manualSlot["overrides"]);
        Check(manualOverrides.Count==3&&new[]{"NRResolutionScale","NRDLSSSRPreset",globalScale}.All(manualOverrides.ContainsKey)
            &&!NnmConfigService.Obj(manualSlot["snapshot"]).ContainsKey(native)
            &&!NnmConfigService.Obj(manualSlot["snapshot"]).ContainsKey("NRIndependentFGBackend"),
            "only edited profile settings become overrides, excluding device defaults, inactive ratios and HDR");
        if(Object.Equals(NnmConfigService.Get(manualDoc.Contract,"pipelineRequest"),true)){
            var request=Field(manualDoc,"NNMPipelinePresetRequest").Value;
            Check(request.EndsWith(":low_latency")&&request.Length==44&&manualDoc.PipelineStatus=="pending","official Lite writes actual one-shot request only at Save");
            Check(!editedLite.ContainsKey("NNMPipelinePresetRequest"),"preset preview does not generate a request");
        }
        Check(svc.Save(manualDoc,svc.PresetValues(manualDoc,"official_balanced")).Status=="Saved","switch away from edited Lite");
        manualDoc=svc.Open(exe,version,manualIni);
        if(Object.Equals(NnmConfigService.Get(manualDoc.Contract,"pipelineRequest"),true)){
            var request=Field(manualDoc,"NNMPipelinePresetRequest").Value;
            Check(request.EndsWith(":balanced")&&manualDoc.PipelineStatus=="pending","new official choice replaces the previous request");
        }
        var beforeCancel=File.ReadAllBytes(manualDoc.ProfilePath);
        var cancelledLite=svc.PresetValues(manualDoc,"official_lite");
        Check(cancelledLite["NRResolutionScale"]=="0.625"&&cancelledLite["NRDLSSSRPreset"]=="10"&&cancelledLite[globalScale]=="5000",
            "reselecting Lite restores manual size, model and ratio");
        cancelledLite["NRResolutionScale"]="0.5";
        manualDoc=svc.Open(exe,version,manualIni);
        var revertedLite=svc.PresetValues(manualDoc,"official_lite");
        Check(revertedLite["NRResolutionScale"]=="0.625"&&beforeCancel.SequenceEqual(File.ReadAllBytes(manualDoc.ProfilePath)),
            "abandoning a preview leaves the saved overrides unchanged");
        revertedLite["NRResolutionScale"]="0.75";
        Check(svc.Save(manualDoc,revertedLite).Status=="Saved","return Lite scale to its shipped value");
        manualSlot=NnmConfigService.Obj(NnmConfigService.Obj(manualDoc.Profile["slots"])["official_lite"]);
        manualOverrides=NnmConfigService.Obj(manualSlot["overrides"]);
        Check(manualOverrides.Count==2&&!manualOverrides.ContainsKey("NRResolutionScale")
            &&Field(manualDoc,"NRAdaptiveTargetFPS").Value=="101"&&Field(manualDoc,"NRHdrBackend").Value=="2"
            &&Field(manualDoc,"NRIndependentFGBackend").Value=="2"&&Field(manualDoc,native).Value=="5500",
            "returning to the shipped scale clears only that override and leaves independent preferences alone");
        if(Object.Equals(NnmConfigService.Get(manualDoc.Contract,"pipelineRequest"),true)){
            var request=Field(manualDoc,"NNMPipelinePresetRequest").Value;
            File.AppendAllText(manualIni,"NNMPipelinePresetResult="+request.Substring(0,33)+"saved\n");
            // Existing file contains only this section, so this simulates a
            // persisted runtime acknowledgement, never a real runtime outcome.
            manualDoc=svc.Open(exe,version,manualIni);
            Check(manualDoc.PipelineStatus=="saved","real receipt parsing correlates the request id");
            Check(svc.Save(manualDoc,svc.PresetValues(manualDoc,"official_max")).Status=="Saved"&&manualDoc.PipelineStatus=="pending"&&Field(manualDoc,"NNMPipelinePresetRequest").Value.EndsWith(":smooth"),"new request ignores old acknowledgement");
            Check(svc.Save(manualDoc,Change("NRHdrBackend","1")).Status=="Saved"&&manualDoc.PipelineStatus=="pending","independent HDR edit retains pending official request");
            Check(svc.Save(manualDoc,Change("NRIntensity","0.45")).Status=="Saved"&&String.IsNullOrEmpty(Field(manualDoc,"NNMPipelinePresetRequest").Value)&&manualDoc.PipelineStatus==null,
                "new managed edit supersedes unapplied official request");
            Check(svc.SaveCustomSlot(manualDoc,"custom_slot_3","Manual motion",Change(input,"3")).Status=="Saved","prepare a stored Custom request");
            Check(svc.Save(manualDoc,svc.PresetValues(manualDoc,"official_balanced")).Status=="Saved"&&manualDoc.PipelineStatus=="pending","queue Balanced before choosing another slot");
            Check(svc.Save(manualDoc,svc.PresetValues(manualDoc,"custom_slot_3")).Status=="Saved"&&String.IsNullOrEmpty(Field(manualDoc,"NNMPipelinePresetRequest").Value)&&manualDoc.PipelineStatus==null,
                "selecting Custom supersedes unapplied official request");
        }
        Check(svc.SaveCustomSlot(d,"custom_slot_1","Scene",Change(input,"3")).Status=="Saved","store explicit FG input");
        Check(svc.PresetValues(d,"custom_slot_1")[input]=="3","custom profile restores an explicit FG request");
        var slot=NnmConfigService.Obj(NnmConfigService.Obj(d.Profile["slots"])["custom_slot_1"]);
        var offline=NnmConfigService.Obj(slot["snapshot"]);
        var hardwareKeys=new[]{"NRIndependentFGBackend","NRDLSSMFGModel","NRDLSSMFGMultiplier","NRDLSSMFGDynamic","NRIndependentXeFGFrames","NRIndependentXeFGDynamic"};
        Check(!hardwareKeys.Any(offline.ContainsKey)&&offline.ContainsKey(native),"Custom keeps dormant ratios and skips only implicit FG device settings");
        var sparse=new Dictionary<string,object>{{old,1},{"NRPresentGuides",2},{"NRAdaptiveTargetFPS",59.94},{"NRIntensity",1.0},{"NRMotionEstimator",1},{strategyKey,2}};
        slot["snapshot"]=sparse;slot["template_version"]=4;
        var apply=svc.PresetValues(d,"custom_slot_1");
        Check(apply.Count==3&&apply[strategyKey]=="2"&&apply["NRMotionEstimator"]=="1"&&apply.ContainsKey("NRIntensity"),"explicit old motion survives, old policies and target FPS stay archived");
        Check(svc.Save(d,apply).Status=="Saved","apply sparse custom");
        var last=NnmConfigService.Obj(d.Profile["last_applied"]);
        Check(hardwareKeys.All(last.ContainsKey)&&last.ContainsKey(native),"last_applied stores the complete live projection for startup comparison");
        var after=NnmConfigService.Obj(NnmConfigService.Obj(d.Profile["slots"])["custom_slot_1"]);
        var stored=NnmConfigService.Obj(after["snapshot"]);
        Check(Convert.ToDouble(stored["NRAdaptiveTargetFPS"])==59.94,"archive a fractional target FPS without applying it");
        Check(stored.Count==sparse.Count&&stored.ContainsKey(old)&&!stored.ContainsKey(sr)&&!stored.ContainsKey(input),"applying Custom cannot expand sparse data");
        svc.ExportPreset(d,file,"full",null,"custom_slot_1");
        var shared=NnmConfigService.Obj(json.DeserializeObject(File.ReadAllText(file)));
        var metadata=NnmConfigService.Obj(shared["metadata"]);
        var fields=NnmConfigService.Obj(shared["settings"]);
        Check((string)metadata["created_with"]=="nr-nexus-slot/5"&&(string)shared["scope"]=="full"&&fields.Count==sparse.Count,"dedicated Slot export is a sparse Full file");
        fields[estimation]=true;fields["NRHdrBackend"]=1;fields["NRPasses"]=1;fields["NRPass4Intensity"]=0.375;
        fields[input]=0;fields["NRDLSSMFGMultiplier"]=2;fields["NRDLSSSRRatioNativeAA"]=7500;
        File.WriteAllText(file,json.Serialize(shared));
        var preview=svc.ImportPreset(d,file);
        Check(!preview.ContainsKey(sr)&&!preview.ContainsKey(mode)&&!preview.ContainsKey(old)&&!preview.ContainsKey("NRPresentGuides")
            &&!preview.ContainsKey("NRAdaptiveTargetFPS")&&!preview.ContainsKey("NRAmdFlowRefinement")&&!preview.ContainsKey("NRHdrBackend")
            &&!preview.ContainsKey("NRDLSSMFGDynamic")&&preview[input]=="0"&&preview["NRDLSSMFGMultiplier"]=="2"&&preview["NRPass4Intensity"]=="0.375","marked Slot previews only supplied managed values without Full migration");
        var gameBefore=File.ReadAllText(ini);
        Check(svc.ImportCustomSlot(d,file,"custom_slot_2","Shared").Status=="Saved"&&File.ReadAllText(ini)==gameBefore,"assign without applying the slot to game settings");
        svc.ExportPreset(d,file,"full",null,"custom_slot_2");
        var copy=NnmConfigService.Obj(NnmConfigService.Obj(json.DeserializeObject(File.ReadAllText(file)))["settings"]);
        Check(copy.Count==preview.Count+3&&copy.ContainsKey(old)&&copy.ContainsKey("NRAdaptiveTargetFPS")&&copy.ContainsKey("NRPresentGuides")
            &&!copy.ContainsKey("NRHdrBackend")&&!copy.ContainsKey(estimation)&&!copy.ContainsKey(sr)&&copy.ContainsKey("NRPass4Intensity"),"Slot round trip preserves archives and inactive layers only");
        svc.ExportPreset(d,file,"quality-multipass",null,"custom_slot_2");
        var narrow=NnmConfigService.Obj(json.DeserializeObject(File.ReadAllText(file)));
        var picture=NnmConfigService.Obj(narrow["settings"]);
        Check((string)NnmConfigService.Get(NnmConfigService.Obj(narrow["metadata"]),"created_with")==version
            &&picture.Count==3&&picture.ContainsKey("NRPasses")&&picture.ContainsKey("NRIntensity")&&(int)picture[strategyKey]==2,
            "narrow slot export keeps the explicit strategy and omits disabled layers and the Slot marker");
        shared["settings"]=new Dictionary<string,object>{{input,4},{"NRPresentGuides",0}};
        File.WriteAllText(file,json.Serialize(shared));
        Check(svc.ImportCustomSlot(d,file,"custom_slot_2","Updated").Status=="Saved","merge a sparse profile into a populated slot");
        svc.ExportPreset(d,file,"full",null,"custom_slot_2");
        var merged=NnmConfigService.Obj(NnmConfigService.Obj(json.DeserializeObject(File.ReadAllText(file)))["settings"]);
        Check((int)merged[input]==4&&(int)merged["NRPresentGuides"]==0&&merged.ContainsKey(old)&&merged.ContainsKey("NRIntensity")&&!merged.ContainsKey(sr),"explicit zero replaces, omitted fields retain their Slot values");
        shared["settings"]=fields;
        Action<string,string> reject=(created,scopeName)=>{
            metadata["created_with"]=created;shared["scope"]=scopeName;File.WriteAllText(file,json.Serialize(shared));
            bool rejected=false;try{svc.ImportPreset(d,file);}catch(InvalidDataException){rejected=true;}
            Check(rejected,"reject malformed slot "+created+" "+scopeName);
        };
        reject("nr-nexus-slot/6","full");reject("nr-nexus-slot/5","quality");reject("nr-nexus-slot/5","slot");
        fields["NRPresentGuides"]=3;reject("nr-nexus-slot/5","full");
        fields["NRPresentGuides"]=0;fields[old]=2;reject("nr-nexus-slot/5","full");
        fields[old]=1;fields["NRMotionEstimator"]=9;reject("nr-nexus-slot/5","full");
        fields["NRMotionEstimator"]=1;fields.Remove("NRDLSSSRRatioNativeAA");metadata["created_with"]="legacy";shared["scope"]="full";
        File.WriteAllText(file,json.Serialize(shared));
        Check(svc.ImportPreset(d,file)[mode]=="6","unmarked Full still migrates legacy DLAA");
        svc.ExportPreset(d,file,"full");
        Check((string)NnmConfigService.Get(NnmConfigService.Obj(NnmConfigService.Obj(json.DeserializeObject(File.ReadAllText(file)))["metadata"]),"created_with")==version,"ordinary game backups never inherit the Slot marker");
        return;
    }
    Check(!svc.ResetValues(d,"quality").Keys.Any(k=>d.Fields.Any(f=>f.Key==k&&f.SlotArchive)),"quality reset leaves motion settings alone");
    Check(svc.SaveCustomSlot(d,"custom_slot_1","Scene").Status=="Saved","create isolated scene fixture");
    Func<IDictionary<string,object>> snapshot=()=>NnmConfigService.Obj(NnmConfigService.Obj(NnmConfigService.Obj(d.Profile["slots"])["custom_slot_1"])["snapshot"]);
    var saved=snapshot();saved[old]=1;
    foreach(var f in d.Fields.Where(f=>f.SlotArchive))saved[f.Key]=Int32.Parse(f.Default);
    var selected=svc.PresetValues(d,"custom_slot_1");
    Check(!selected.ContainsKey(old)&&!d.Fields.Any(f=>f.SlotArchive&&selected.ContainsKey(f.Key)),"archived fields cannot enter game settings");
    Check(svc.SaveCustomSlot(d,"custom_slot_1","Scene").Status=="Saved"&&(int)snapshot()[old]==1
        &&d.Fields.Where(f=>f.SlotArchive).All(f=>Object.Equals(snapshot()[f.Key],saved[f.Key])),"preserve all eleven legacy Slot fields");
 }
}
