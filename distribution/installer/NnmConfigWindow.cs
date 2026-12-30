using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Globalization;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;

namespace NexusSetup
{
    public sealed partial class NnmWindow
    {
        sealed class ConfigChoice
        {
            public string Key {get;private set;}
            public string Value {get;private set;}
            public ConfigChoice(string key,string value){Key=key;Value=value;}
            public override string ToString(){return Value;}
        }
        void StyleConfigCombo(ComboBox combo)
        {
            combo.Foreground=Text;combo.Background=Surface;combo.BorderBrush=BorderBrushColor;
            combo.ItemContainerStyle=ComboItemStyle();combo.Template=ComboTemplate();
        }
        static string Value(IDictionary<string,object> raw,string key)
        {object value;return raw!=null&&raw.TryGetValue(key,out value)?Convert.ToString(value):null;}
        static bool IsRunning(string exe,string carrierIni)
        {
            var paths=new[]{exe,String.IsNullOrEmpty(carrierIni)?null:Path.Combine(Path.GetDirectoryName(carrierIni),"nexus-carrier.exe")};
            foreach(string targetPath in paths.Where(p=>!String.IsNullOrEmpty(p)))
                foreach(Process process in Process.GetProcessesByName(Path.GetFileNameWithoutExtension(targetPath)))using(process)
                    try{if(String.Equals(process.MainModule.FileName,targetPath,StringComparison.OrdinalIgnoreCase))return true;}catch(System.ComponentModel.Win32Exception){}catch(InvalidOperationException){}
            return false;
        }
        NnmConfigService ConfigService(){return profileRoot==null?new NnmConfigService(stateRoot):new NnmConfigService(stateRoot,profileRoot);}
        async Task ReviewPendingConfig()
        {
            if(plan==null||target==null||!Installed(plan))return;
            try{
                var service=ConfigService();string exe=target.Exe,source=Value(plan.Raw,"sourceConfig"),carrier=Value(plan.Raw,"carrierConfig"),native=Value(plan.Raw,"config"),version=Value(plan.Raw,"installedVersion");
                if(String.IsNullOrWhiteSpace(version))return;
                var doc=await Task.Run(()=>service.Open(exe,version,native,source,carrier,IsRunning(exe,carrier)));
                var pending=service.PreviewDraft(doc);if(pending.Count==0)return;
                string detail=String.Join("\n",pending.Select(kv=>kv.Key+" = "+kv.Value));
                if(MessageBox.Show(this,detail,T("Preview")+" · "+T("Settings and presets"),MessageBoxButton.OKCancel,MessageBoxImage.Question)==MessageBoxResult.OK){
                    var result=await Task.Run(()=>service.ApplyDraft(doc));
                    if(result.Status=="Conflict"){
                        string differences=String.Join("\n",result.Conflicts.Select(x=>x.Key+": "+x.Current+" → "+x.Proposed));
                        if(MessageBox.Show(this,result.Reason+"\n"+differences,T("Confirm"),MessageBoxButton.OKCancel,MessageBoxImage.Question)==MessageBoxResult.OK)
                            result=await Task.Run(()=>service.ApplyDraft(doc,true));
                    }
                    activity.Text=result.Status+" · "+result.Reason;
                }
            }catch(Exception ex){Error("Settings and presets",ex.Message);}
        }
        async Task OpenSettings()
        {
            if(target==null||busy)return;
            var context=plan;var config=ConfigService();
            string source=Value(context==null?null:context.Raw,"sourceConfig"),
                carrier=Value(context==null?null:context.Raw,"carrierConfig"),
                native=Value(context==null?null:context.Raw,"config");
            string ver=context==null?versionChoice:(Installed(context)?Value(context.Raw,"installedVersion"):context.Version);
            if(String.IsNullOrEmpty(ver))ver=context!=null&&Installed(context)?"Unknown":Version;
            string exe=target.Exe;
            if(!Installed(context)&&!String.Equals(State(context),"Incomplete",StringComparison.OrdinalIgnoreCase)){source=carrier=native=null;}
            NnmConfigDocument doc;
            try{doc=await Task.Run(()=>config.Open(exe,ver,native,source,carrier,IsRunning(exe,carrier)));}
            catch(Exception ex){Error("Settings and presets",ex.Message);return;}
            Func<string,string> configText=key=>NnmConfigService.Translate(doc,lang.Code,key)??T(key);
            var dlg=Dialog(T("Settings and presets")+" · "+selected.Name,800,680);var root=new Grid{Margin=new Thickness(18)};
            root.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});root.RowDefinitions.Add(new RowDefinition());root.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});dlg.Content=root;
            string pipelineStatus=String.IsNullOrEmpty(doc.PipelineStatus)?"":Char.ToUpperInvariant(doc.PipelineStatus[0])+doc.PipelineStatus.Substring(1);
            var top=Stack();var status=Label(doc.Version+" · "+(doc.IsDraft?T("Pending"):doc.Reason??T("Ready"))+" "+T(pipelineStatus),13,Muted);
            top.Children.Add(status);if(doc.RecoveryRequired){top.Children.Add(Btn("Recover","RecoverGameConfig",async()=>{var result=await Task.Run(()=>config.RecoverConfiguration(doc));status.Text=result.Status+" · "+result.Reason;if(result.Status=="Saved"||result.Status=="Ready")dlg.Close();},true));}if(doc.Running)top.Children.Add(Label(T("Game settings are saved for the next launch."),14,Muted));
            Func<NnmConfigPreset,string> srHint=p=>{
                if(String.IsNullOrEmpty(p.RecommendedMode))return "";
                var mode=doc.Fields.Single(f=>f.Key=="NRDLSSSRMode");
                return "DLSS SR · "+T("Recommended")+" · "+T(mode.Choices[p.RecommendedMode]);
            };
            var presets=new WrapPanel();
            foreach(var p in doc.Presets){
                var item=p;var button=Btn(item.Label,"Preset_"+item.Id,()=>{});button.IsEnabled=item.Available;
                if(item.RecommendedMode!=null)button.ToolTip=srHint(item);
                presets.Children.Add(button);
            }
            if(doc.SingleProfiles)top.Children.Add(Label(T("The game applies supported requests at launch."),13,Muted));
            top.Children.Add(presets);Row(root,top,0);
            var groups=Stack();var scroll=new ScrollViewer{Content=groups,VerticalScrollBarVisibility=ScrollBarVisibility.Auto};Row(root,scroll,1);
            var changes=new Dictionary<string,string>(StringComparer.Ordinal);
            var editors=new Dictionary<string,Action<string>>(StringComparer.Ordinal);
            var previewBaseline=new Dictionary<string,string>();
            var previewValues=new Dictionary<string,string>();
            Action refreshControllerLabels=()=>{};
            Action<NnmConfigField,string> update=(f,v)=>{
                // Returning to the original game value can still override the selected recipe.
                if(v==f.Value&&!previewValues.ContainsKey(f.Key)&&!NnmConfigService.ExplicitChoice(doc,f))changes.Remove(f.Key);
                else changes[f.Key]=v;
                if(f.Key=="UiGamepadIcons")refreshControllerLabels();
            };
            Action<IDictionary<string,string>> preview=values=>{
                if(values==null)return;
                foreach(var kv in values){var f=doc.Fields.FirstOrDefault(x=>x.Key==kv.Key);if(f!=null){update(f,kv.Value);Action<string> set;if(editors.TryGetValue(kv.Key,out set))set(kv.Value);}}
                status.Text=T("Preview")+" · "+changes.Count;
            };
            Action<string> previewProfile=id=>{
                var values=config.PresetValues(doc,id);
                if(!doc.SingleProfiles){preview(values);return;}
                foreach(var prior in previewValues){
                    string current;
                    if(!changes.TryGetValue(prior.Key,out current)||current!=prior.Value)continue;
                    var original=previewBaseline[prior.Key];
                    if(original==null)changes.Remove(prior.Key);else changes[prior.Key]=original;
                    Action<string> set;
                    if(editors.TryGetValue(prior.Key,out set))set(original??doc.Fields.Single(f=>f.Key==prior.Key).Value);
                }
                previewBaseline.Clear();previewValues.Clear();
                foreach(var pair in values){
                    previewBaseline[pair.Key]=changes.ContainsKey(pair.Key)?changes[pair.Key]:null;
                    changes[pair.Key]=previewValues[pair.Key]=pair.Value;
                    Action<string> set;if(editors.TryGetValue(pair.Key,out set))set(pair.Value);
                }
                var hint=srHint(doc.Presets.Single(p=>p.Id==id));
                status.Text=T("Preview")+" · "+changes.Count+(hint.Length>0?"   "+hint:"");
            };
            int presetIndex=0;
            foreach(var p in doc.Presets){
                var item=p;var button=(Button)presets.Children[presetIndex++];
                button.Click+=(s,e)=>{try{previewProfile(item.Id);}catch(Exception ex){status.Text=ex.Message;}};
            }
            var slotBar=new WrapPanel();
            var slotChoice=Combo(new[]{T("Custom")+" 1",T("Custom")+" 2",T("Custom")+" 3"},"CustomSlotChoice");
            slotChoice.SelectedIndex=0;slotChoice.IsEnabled=!doc.IsDraft&&!doc.Running;slotBar.Children.Add(slotChoice);
            var slotName=new TextBox{Margin=new Thickness(3,2,3,2),MinWidth=150,MinHeight=30,VerticalAlignment=VerticalAlignment.Center,Background=Surface,Foreground=Text,CaretBrush=Text,BorderBrush=BorderBrushColor};
            AutomationName(slotName,"CustomSlotName");slotBar.Children.Add(slotName);
            Func<string> slotId=()=> "custom_slot_"+(slotChoice.SelectedIndex+1);
            Action refreshSlot=()=>{var current=doc.Presets.FirstOrDefault(x=>x.Id==slotId());slotName.Text=current==null?"":current.Label;};
            slotChoice.SelectionChanged+=(o,a)=>refreshSlot();refreshSlot();
            Func<bool,Task> saveSlot=async rename=>{
                if(doc.IsDraft||doc.Running)return;
                string id=slotId(),name=slotName.Text;
                var current=doc.Presets.FirstOrDefault(x=>x.Id==id);
                if(!rename&&current!=null&&current.Available&&MessageBox.Show(dlg,T("Overwrite custom slot?"),T("Confirm"),MessageBoxButton.OKCancel,MessageBoxImage.Question)!=MessageBoxResult.OK)return;
                try{
                    var qualityKeys=new HashSet<string>(doc.Fields.Where(x=>doc.SingleProfiles?x.SlotManaged:NnmConfigService.PictureField(x)||(!doc.UnifiedScene&&x.Key=="NRPresentGuides")).Select(x=>x.Key),StringComparer.Ordinal); var edited=changes.Where(x=>qualityKeys.Contains(x.Key)).ToDictionary(x=>x.Key,x=>x.Value,StringComparer.Ordinal);
                    var result=await Task.Run(()=>rename?config.RenameCustomSlot(doc,id,name):config.SaveCustomSlot(doc,id,name,edited));
                    if(result.Status=="Conflict"&&!rename&&MessageBox.Show(dlg,result.Reason,T("Confirm"),MessageBoxButton.OKCancel,MessageBoxImage.Question)==MessageBoxResult.OK)
                        result=await Task.Run(()=>config.SaveCustomSlot(doc,id,name,edited,true));
                    status.Text=T(result.Status)+" · "+result.Reason;
                    if(result.Status=="Saved"){
                        doc=await Task.Run(()=>config.Open(exe,ver,native,source,carrier,IsRunning(exe,carrier)));
                        int index=0;foreach(var value in doc.Presets){if(index>=presets.Children.Count)break;var button=(Button)presets.Children[index++];button.Content=T(value.Label);button.IsEnabled=value.Available;}
                        refreshSlot();
                    }
                }catch(Exception ex){status.Text=ex.Message;}
            };
            var storeSlot=Btn("Save custom slot","SaveCustomSlot",async()=>await saveSlot(false));storeSlot.IsEnabled=slotChoice.IsEnabled;slotBar.Children.Add(storeSlot);
            var renameSlot=Btn("Rename","RenameCustomSlot",async()=>await saveSlot(true));renameSlot.IsEnabled=slotChoice.IsEnabled;slotBar.Children.Add(renameSlot);
            if(doc.SingleProfiles){
                var importSlot=Btn("Import custom slot","ImportCustomSlot",async()=>{
                    var file=new Microsoft.Win32.OpenFileDialog{Filter="NR Nexus (*.nrnexus.json)|*.nrnexus.json"};
                    if(file.ShowDialog(dlg)!=true)return;
                    var id=slotId();var name=slotName.Text;
                    if(doc.Presets.Any(p=>p.Id==id&&p.Available)&&MessageBox.Show(dlg,T("Overwrite custom slot?"),T("Confirm"),MessageBoxButton.OKCancel,MessageBoxImage.Question)!=MessageBoxResult.OK)return;
                    if(String.IsNullOrWhiteSpace(name))name=Path.GetFileNameWithoutExtension(file.FileName);
                    var path=file.FileName;
                    try{
                        var result=await Task.Run(()=>config.ImportCustomSlot(doc,path,id,name));
                        status.Text=T(result.Status)+" · "+result.Reason;
                        if(result.Status=="Saved"){
                            var item=doc.Presets.Single(p=>p.Id==id);
                            item.Label=name;item.Available=true;
                            var button=(Button)presets.Children[doc.Presets.IndexOf(item)];
                            button.Content=name;button.IsEnabled=true;refreshSlot();
                        }
                    }catch(Exception ex){status.Text=ex.Message;}
                });
                importSlot.IsEnabled=slotChoice.IsEnabled;slotBar.Children.Add(importSlot);
                var exportSlot=Btn("Export custom slot","ExportCustomSlot",()=>{
                    var file=new Microsoft.Win32.SaveFileDialog{Filter="NR Nexus (*.nrnexus.json)|*.nrnexus.json",AddExtension=true,DefaultExt=".nrnexus.json"};
                    if(file.ShowDialog(dlg)==true)try{config.ExportPreset(doc,file.FileName,"full",null,slotId());status.Text=T("Export");}catch(Exception ex){status.Text=ex.Message;}
                });
                exportSlot.IsEnabled=slotChoice.IsEnabled;slotBar.Children.Add(exportSlot);
            }
            top.Children.Add(slotBar);
            Func<NnmConfigField,bool> separateSizeField=f=>f.Key=="NRDLSSSRQuality"||f.Key=="NRDLSSSRGlobalRatio"||
                f.Key=="NRDLSSSRUnifiedRatio"||f.Key.StartsWith("NRDLSSSRRatio",StringComparison.Ordinal);
            foreach(var group in doc.Fields.Where(f=>f.Scope!="internal"&&(!doc.SingleProfiles||!separateSizeField(f))).GroupBy(f=>f.Group??T("Advanced"))){
                var header=configText(group.Key);
                if(doc.SingleProfiles&&group.Key=="Depth and motion")header+=" · "+T("Advanced");
                var children=Stack();var expander=new Expander{Header=header,Content=children,Foreground=Text,Margin=new Thickness(0,5,0,5)};
                bool built=false;expander.Expanded+=(s,e)=>{
                    if(built)return;built=true;
                    IEnumerable<NnmConfigField> rows=group;
                    if(doc.SingleProfiles)rows=group.OrderBy(f=>f.Stage>0?f.Stage:
                        f.Key=="NRHookPoint"||f.Key=="NRAutoFgFallback"||f.Key=="NRFollowInputRes"||f.Key=="NRResolutionScale"?1:5);
                    foreach(var f in rows){
                        if(doc.SingleProfiles&&f.Key=="NRDLSSSRMode"){
                            children.Children.Add(RenderSizeEditor(doc,f,changes,editors,update));
                            continue;
                        }
                        var field=f;var row=new Grid{Margin=new Thickness(5,3,5,3)};
                        row.ColumnDefinitions.Add(new ColumnDefinition());row.ColumnDefinitions.Add(new ColumnDefinition{Width=new GridLength(230)});
                        var caption=configText(f.Label??f.Key);
                        if(doc.SingleProfiles){
                            if(f.Stage>0)caption=T("Pass %u").Replace("%u",f.Stage.ToString())+" · "+caption;
                            if(f.Key=="NRDLSSMFGModel")caption+=" (Streamline)";
                            if(f.Key=="NRAutoFgFallback")caption+=" (DX12 NR → Present)";
                            if(f.Key=="NRPresentMVecUnits")caption+=" (DLSS-G)";
                            if(f.Key=="NRDLSSMFGDynamicTarget"||f.Key=="NRIndependentFGDynamicTargetFps")
                                caption+=" · 0 = "+T("Auto");
                            if(f.Key=="NRStreamlineLimitFps"||f.Key=="NRIndependentFGOutputFps"||f.Key=="NRIndependentXeLLOutputFps")
                                caption+=" · 0 = "+T("No extra FPS cap");
                            if(f.Key.StartsWith("NRIndependentXeFGDynamic",StringComparison.Ordinal))caption="XeSS-FG · "+caption;
                            if(f.Key.StartsWith("NRIndependentVFGDynamic",StringComparison.Ordinal))caption="VFG · "+caption;
                            if(f.Key=="NRAmdFlowRefinement"||f.Key=="NRNvofPreset")
                                children.Children.Add(Label(T(f.Key=="NRNvofPreset"?"NVIDIA Optical Flow":"AMD FidelityFX"),14,Muted));
                        }
                        var label=Label(caption,14);var hint=f.Owner+" · "+f.Key+" · "+f.Availability;
                        if(doc.SingleProfiles&&f.Key=="NRSceneFeed")
                            hint=T("Finds game motion and depth and fills in missing motion for neural rendering, upscaling and frame generation. In supported games, upscaling can run inside the engine.")+Environment.NewLine+hint;
                        label.ToolTip=hint;Col(row,label,0);
                        string v=changes.ContainsKey(f.Key)?changes[f.Key]:f.Value??"";
                        bool enabled=f.Availability=="Available";
                        if(f.BindingKind=="controller"){
                            Col(row,RenderControllerEditor(doc,field,changes,editors,update,configText,action=>refreshControllerLabels=action),1);
                        }else if(f.Kind=="boolean"||NnmConfigService.FgSwitch(doc,f)){
                            var check=new CheckBox{IsChecked=NnmConfigService.SwitchOn(doc,f,v),IsEnabled=enabled,Foreground=Text,VerticalAlignment=VerticalAlignment.Center};
                            AutomationName(check,f.Key);bool initializing=false;
                            check.Checked+=(o,a)=>{if(!initializing)update(field,NnmConfigService.FgSwitch(doc,field)&&field.Value=="2"?"2":"1");};check.Unchecked+=(o,a)=>{if(!initializing)update(field,"0");};
                            editors[f.Key]=str=>{initializing=true;check.IsChecked=NnmConfigService.SwitchOn(doc,field,str);initializing=false;};Col(row,check,1);
                        }else if(f.Choices!=null&&f.Choices.Count>0){
                            var items=f.Choices.Select(x=>new ConfigChoice(x.Key,configText(x.Value))).ToList();
                            var combo=new ComboBox{ItemsSource=items,DisplayMemberPath="Value",SelectedValuePath="Key",IsEnabled=enabled,Margin=new Thickness(2),MinHeight=30};
                            StyleConfigCombo(combo);AutomationName(combo,f.Key);bool initializing=false;
                            var inherited=f.Key=="NRPresentRestoreScope"?Label(configText("Inherited"),12,Muted):null;
                            Action showInherited=()=>{if(inherited!=null)inherited.Visibility=combo.SelectedValue==null?Visibility.Visible:Visibility.Collapsed;};
                            editors[f.Key]=str=>{
                                initializing=true;
                                // Only a stored or imported main-model request can introduce legacy value 3.
                                if(doc.SingleProfiles&&field.Key=="NRPreset")
                                    combo.ItemsSource=str=="3"?items.Concat(new[]{new ConfigChoice("3",T("Saved: %s").Replace("%s","3"))}).ToList():items;
                                combo.SelectedValue=str;initializing=false;showInherited();
                            };
                            editors[f.Key](v);
                            combo.SelectionChanged+=(o,a)=>{showInherited();if(!initializing&&combo.SelectedValue!=null)update(field,Convert.ToString(combo.SelectedValue));};
                            if(inherited==null)Col(row,combo,1);else{var panel=Stack();panel.Children.Add(combo);panel.Children.Add(inherited);Col(row,panel,1);}
                        }else{
                            var input=new TextBox{Text=v,IsReadOnly=!enabled,Margin=new Thickness(2),MinHeight=28,Background=Surface,Foreground=Text,CaretBrush=Text,BorderBrush=BorderBrushColor,Padding=new Thickness(6,3,6,3),ToolTip=f.Minimum.HasValue?f.Minimum+" – "+f.Maximum:f.Availability};
                            if(doc.SingleProfiles&&(f.Key=="NRDLSSMFGDynamicTarget"||f.Key=="NRStreamlineLimitFps"))
                                input.ToolTip="0 / "+f.MinimumNonzero+" – "+f.Maximum+" FPS";
                            AutomationName(input,f.Key);bool initializing=false;
                            input.TextChanged+=(o,a)=>{if(!initializing)update(field,input.Text);};
                            editors[f.Key]=str=>{initializing=true;input.Text=str;initializing=false;};Col(row,input,1);
                        }
                        children.Children.Add(row);
                    }
                };
                groups.Children.Add(expander);
            }
            var bar=new WrapPanel(); var scopes=new[]{new ConfigChoice("quality",T("Quality")),new ConfigChoice("quality-multipass",T("Quality + Multi-Pass")),new ConfigChoice("full",T("Full backup"))};var scopeBox=new ComboBox{ItemsSource=scopes,DisplayMemberPath="Value",SelectedValuePath="Key",SelectedIndex=0,MinWidth=130,Margin=new Thickness(3)}; StyleConfigCombo(scopeBox);AutomationName(scopeBox,"PresetScope");
            if(!doc.SingleProfiles)bar.Children.Add(scopeBox);
            Func<string> scope=()=>Convert.ToString(scopeBox.SelectedValue??"quality");
            bar.Children.Add(Btn("Save","SaveGameSettings",async()=>{
                try{
                    var saved=await Task.Run(()=>config.Save(doc,changes));
                    if(saved.Status=="Conflict"){
                        string detail=String.Join("\n",saved.Conflicts.Select(x=>x.Key+": "+x.Current+" → "+x.Proposed));
                        if(MessageBox.Show(dlg,detail,T("Confirm"),MessageBoxButton.OKCancel,MessageBoxImage.Question)==MessageBoxResult.OK)
                            saved=await Task.Run(()=>config.Save(doc,changes,true));
                    }
                    if(saved.Status=="Saved"||saved.Status=="Pending"){changes.Clear();previewBaseline.Clear();previewValues.Clear();status.Text=saved.Status+" · "+T("Game settings are saved for the next launch.");}
                    else status.Text=saved.Reason;
                }catch(Exception ex){status.Text=ex.Message;}
            },true));
            if(doc.SingleProfiles){
                var fileScope=new StackPanel{Orientation=Orientation.Horizontal,Margin=new Thickness(8,0,4,0)};
                fileScope.Children.Add(Label(T("Reset")+" / "+T("Export"),14,Muted));
                fileScope.Children.Add(scopeBox);
                bar.Children.Add(fileScope);
            }
            bar.Children.Add(Btn("Reset","ResetGameSettings",()=>{try{preview(config.ResetValues(doc,scope()));}catch(Exception ex){status.Text=ex.Message;}}));
            bar.Children.Add(Btn("Import","ImportGamePreset",()=>{var file=new Microsoft.Win32.OpenFileDialog{Filter="NR Nexus (*.nrnexus.json)|*.nrnexus.json"};if(file.ShowDialog(dlg)==true)try{preview(config.ImportPreset(doc,file.FileName));}catch(Exception ex){status.Text=ex.Message;}}));
            bar.Children.Add(Btn("Export","ExportGamePreset",()=>{var file=new Microsoft.Win32.SaveFileDialog{Filter="NR Nexus (*.nrnexus.json)|*.nrnexus.json",AddExtension=true,DefaultExt=".nrnexus.json"};if(file.ShowDialog(dlg)==true)try{var oldValues=new Dictionary<NnmConfigField,string>();foreach(var field in doc.Fields.Where(x=>changes.ContainsKey(x.Key))){oldValues[field]=field.Value;field.Value=changes[field.Key];}try{config.ExportPreset(doc,file.FileName,scope(),changes);status.Text=T("Export");}finally{foreach(var item in oldValues)item.Key.Value=item.Value;}}catch(Exception ex){status.Text=ex.Message;}}));
            bar.Children.Add(Btn("Cancel","CloseGameSettings",()=>dlg.Close()));Row(root,bar,2);dlg.ShowDialog();
        }
        FrameworkElement RenderControllerEditor(NnmConfigDocument doc,NnmConfigField field,Dictionary<string,string> changes,
            Dictionary<string,Action<string>> editors,Action<NnmConfigField,string> update,Func<string,string> configText,Action<Action> bindRefresh)
        {
            var chord=Stack();var buttons=new WrapPanel();chord.Children.Add(buttons);
            var hint=Label("",12,Muted);chord.Children.Add(hint);
            var checks=new Dictionary<int,CheckBox>();
            bool enabled=field.Availability=="Available";
            bool initializing=false;
            Func<int> selectedMask=()=>checks.Where(kv=>kv.Value.IsChecked==true).Aggregate(0,(mask,kv)=>mask|kv.Key);
            Action refreshHint=()=>{
                var mask=selectedMask();
                hint.Text=mask==0?T("Unbound"):NnmConfigService.IsControllerChordValid(field,mask)?"":T("Select at least two buttons or clear the binding.");
            };
            Action changed=()=>{
                if(initializing)return;
                refreshHint();update(field,selectedMask().ToString(CultureInfo.InvariantCulture));
            };
            foreach(var kv in field.ControllerButtons.OrderBy(x=>x.Key)){
                var check=new CheckBox{Foreground=Text,IsEnabled=enabled,Margin=new Thickness(0,3,8,3),MinHeight=26};
                AutomationName(check,field.Key+"_"+kv.Key.ToString(CultureInfo.InvariantCulture));
                check.Checked+=(o,a)=>changed();check.Unchecked+=(o,a)=>changed();
                checks.Add(kv.Key,check);buttons.Children.Add(check);
            }
            Action refreshControllerLabels=()=>{
                var styleField=doc.Fields.FirstOrDefault(x=>x.Key=="UiGamepadIcons");
                int style=0;string raw=null;
                if(styleField!=null&&!changes.TryGetValue(styleField.Key,out raw))raw=styleField.Value;
                if(!Int32.TryParse(raw,out style)||style<0)style=0;
                foreach(var kv in checks){
                    var names=field.ControllerButtons[kv.Key];
                    kv.Value.Content=configText(names[style<names.Length?style:0]);
                }
            };
            editors[field.Key]=str=>{
                initializing=true;int mask;
                if(!Int32.TryParse(str,NumberStyles.None,CultureInfo.InvariantCulture,out mask))mask=0;
                foreach(var kv in checks)kv.Value.IsChecked=(mask&kv.Key)!=0;
                initializing=false;refreshHint();
            };
            bindRefresh(refreshControllerLabels);refreshControllerLabels();
            editors[field.Key](changes.ContainsKey(field.Key)?changes[field.Key]:field.Value??"");AutomationName(chord,field.Key);return chord;
        }
        FrameworkElement RenderSizeEditor(NnmConfigDocument doc,NnmConfigField mode,Dictionary<string,string> changes,
            Dictionary<string,Action<string>> editors,Action<NnmConfigField,string> update)
        {
            var unified=doc.Fields.Single(f=>f.Key=="NRDLSSSRUnifiedRatio");
            var ratio=doc.Fields.Single(f=>f.Key=="NRDLSSSRGlobalRatio");
            Func<NnmConfigField,string> read=f=>changes.ContainsKey(f.Key)?changes[f.Key]:f.Value;
            var row=new Grid{Margin=new Thickness(5,3,5,3)};
            row.ColumnDefinitions.Add(new ColumnDefinition());
            row.ColumnDefinitions.Add(new ColumnDefinition{Width=new GridLength(230)});
            Col(row,Label(T("DLSS SR render size"),14),0);
            var group=Stack();Col(row,group,1);
            var choices=mode.Choices.Select(x=>new ConfigChoice(x.Key,T(x.Key=="0"?"Follows the game":x.Value))).ToList();
            choices.Add(new ConfigChoice("percent",T("Custom ratio (%)")));
            var combo=new ComboBox{DisplayMemberPath="Value",SelectedValuePath="Key",Margin=new Thickness(2),MinHeight=30};
            StyleConfigCombo(combo);AutomationName(combo,mode.Key);group.Children.Add(combo);
            var input=new TextBox{Margin=new Thickness(2),MinHeight=28,Background=Surface,Foreground=Text,CaretBrush=Text,
                BorderBrush=BorderBrushColor,Padding=new Thickness(6,3,6,3),ToolTip="33.33 – 100 %"};
            AutomationName(input,ratio.Key);group.Children.Add(input);
            var culture=CultureInfo.CurrentCulture;
            bool refreshing=false;
            Action refresh=()=>{
                refreshing=true;
                try{
                    var list=choices.ToList();
                    var choice=NnmConfigService.SrSizeChoice(doc,read);
                    if(choice=="inherited")list.Add(new ConfigChoice("inherited",T("Saved per-mode ratios")));
                    combo.ItemsSource=list;
                    combo.SelectedValue=choice;
                    input.Visibility=Equals(combo.SelectedValue,"percent")?Visibility.Visible:Visibility.Collapsed;
                    decimal raw;
                    input.Text=Decimal.TryParse(read(ratio),NumberStyles.None,CultureInfo.InvariantCulture,out raw)&&raw>0?(raw/100m).ToString(culture):"";
                }finally{refreshing=false;}
            };
            combo.IsEnabled=new[]{mode,unified,ratio}.All(f=>f.Availability=="Available");
            input.IsEnabled=combo.IsEnabled;
            combo.SelectionChanged+=(s,e)=>{
                if(refreshing||combo.SelectedValue==null)return;
                var key=(string)combo.SelectedValue;
                if(key=="inherited")return;
                update(mode,key=="percent"?"0":key);update(unified,"1");
                update(ratio,key=="percent"?(read(ratio)=="0"?"":read(ratio)):"0");
                refresh();
                if(key=="percent"){input.Focus();input.SelectAll();}
            };
            input.TextChanged+=(s,e)=>{
                if(refreshing)return;
                decimal percent;
                bool valid=Decimal.TryParse(input.Text,NumberStyles.AllowDecimalPoint,culture,out percent)&&percent>=33.33m&&percent<=100m&&percent*100m==Decimal.Truncate(percent*100m);
                if(valid){update(mode,"0");update(unified,"1");}
                update(ratio,valid?(percent*100m).ToString("0",CultureInfo.InvariantCulture):"");
            };
            foreach(var field in doc.Fields.Where(f=>f==mode||f==unified||f==ratio||f.Key.StartsWith("NRDLSSSRRatio",StringComparison.Ordinal)))
                editors[field.Key]=value=>refresh();
            refresh();
            return row;
        }
        static void AutomationName(FrameworkElement control,string name){System.Windows.Automation.AutomationProperties.SetName(control,name);System.Windows.Automation.AutomationProperties.SetAutomationId(control,name);}
    }
}
