using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;

namespace NexusSetup
{
    public sealed partial class NnmWindow
    {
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
            var dlg=Dialog(T("Settings and presets")+" · "+selected.Name,800,680);var root=new Grid{Margin=new Thickness(18)};
            root.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});root.RowDefinitions.Add(new RowDefinition());root.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});dlg.Content=root;
            var top=Stack();var status=Label(doc.Version+" · "+(doc.IsDraft?"Pending":doc.Reason??T("Ready"))+" "+(doc.PipelineStatus??""),13,Muted);
            top.Children.Add(status);if(doc.Running)top.Children.Add(Label(T("Game settings are saved for the next launch."),14,Muted));
            var presets=new WrapPanel();
            foreach(var p in doc.Presets){
                var item=p;var button=Btn(item.Label,"Preset_"+item.Id,()=>{});button.IsEnabled=item.Available;presets.Children.Add(button);
            }
            top.Children.Add(presets);Row(root,top,0);
            var groups=Stack();var scroll=new ScrollViewer{Content=groups,VerticalScrollBarVisibility=ScrollBarVisibility.Auto};Row(root,scroll,1);
            var changes=new Dictionary<string,string>(StringComparer.Ordinal);
            var editors=new Dictionary<string,Action<string>>(StringComparer.Ordinal);
            Action<NnmConfigField,string> update=(f,v)=>{if(v==f.Value)changes.Remove(f.Key);else changes[f.Key]=v;};
            Action<IDictionary<string,string>> preview=values=>{
                if(values==null)return;
                foreach(var kv in values){var f=doc.Fields.FirstOrDefault(x=>x.Key==kv.Key);if(f!=null){update(f,kv.Value);Action<string> set;if(editors.TryGetValue(kv.Key,out set))set(kv.Value);}}
                status.Text=T("Preview")+" · "+changes.Count;
            };
            int presetIndex=0;
            foreach(var p in doc.Presets){
                var item=p;var button=(Button)presets.Children[presetIndex++];
                button.Click+=(s,e)=>{try{preview(config.PresetValues(doc,item.Id));}catch(Exception ex){status.Text=ex.Message;}};
            }
            foreach(var group in doc.Fields.Where(f=>f.Scope!="internal").GroupBy(f=>f.Group??T("Advanced"))){
                var children=Stack();var expander=new Expander{Header=T(group.Key),Content=children,Foreground=Text,Margin=new Thickness(0,5,0,5)};
                bool built=false;expander.Expanded+=(s,e)=>{
                    if(built)return;built=true;
                    foreach(var f in group){
                        var field=f;var row=new Grid{Margin=new Thickness(5,3,5,3)};
                        row.ColumnDefinitions.Add(new ColumnDefinition());row.ColumnDefinitions.Add(new ColumnDefinition{Width=new GridLength(230)});
                        var label=Label(T(f.Label??f.Key),14);label.ToolTip=f.Owner+" · "+f.Key+" · "+f.Availability;Col(row,label,0);
                        string v=changes.ContainsKey(f.Key)?changes[f.Key]:f.Value??"";
                        bool enabled=f.Availability=="Available";
                        if(f.Kind=="boolean"){
                            var check=new CheckBox{IsChecked=v=="1"||String.Equals(v,"true",StringComparison.OrdinalIgnoreCase),IsEnabled=enabled,Foreground=Text,VerticalAlignment=VerticalAlignment.Center};
                            AutomationName(check,f.Key);bool initializing=false;
                            check.Checked+=(o,a)=>{if(!initializing)update(field,"1");};check.Unchecked+=(o,a)=>{if(!initializing)update(field,"0");};
                            editors[f.Key]=str=>{initializing=true;check.IsChecked=str=="1"||str=="true";initializing=false;};Col(row,check,1);
                        }else if(f.Choices!=null&&f.Choices.Count>0){
                            var combo=new ComboBox{ItemsSource=f.Choices.Select(x=>new KeyValuePair<string,string>(x.Key,T(x.Value))).ToList(),DisplayMemberPath="Value",SelectedValuePath="Key",SelectedValue=v,IsEnabled=enabled,Margin=new Thickness(2),MinHeight=30};
                            AutomationName(combo,f.Key);bool initializing=false;
                            combo.SelectionChanged+=(o,a)=>{if(!initializing&&combo.SelectedValue!=null)update(field,Convert.ToString(combo.SelectedValue));};
                            editors[f.Key]=str=>{initializing=true;combo.SelectedValue=str;initializing=false;};Col(row,combo,1);
                        }else{
                            var input=new TextBox{Text=v,IsReadOnly=!enabled,Margin=new Thickness(2),MinHeight=28,ToolTip=f.Minimum.HasValue?f.Minimum+" – "+f.Maximum:f.Availability};
                            AutomationName(input,f.Key);bool initializing=false;
                            input.TextChanged+=(o,a)=>{if(!initializing)update(field,input.Text);};
                            editors[f.Key]=str=>{initializing=true;input.Text=str;initializing=false;};Col(row,input,1);
                        }
                        children.Children.Add(row);
                    }
                };
                groups.Children.Add(expander);
            }
            var bar=new WrapPanel();
            bar.Children.Add(Btn("Save","SaveGameSettings",async()=>{
                try{
                    var saved=await Task.Run(()=>config.Save(doc,changes));
                    if(saved.Status=="Conflict"){
                        string detail=String.Join("\n",saved.Conflicts.Select(x=>x.Key+": "+x.Current+" → "+x.Proposed));
                        if(MessageBox.Show(dlg,detail,T("Confirm"),MessageBoxButton.OKCancel,MessageBoxImage.Question)==MessageBoxResult.OK)
                            saved=await Task.Run(()=>config.Save(doc,changes,true));
                    }
                    if(saved.Status=="Saved"||saved.Status=="Pending"){changes.Clear();status.Text=saved.Status+" · "+T("Game settings are saved for the next launch.");}
                    else status.Text=saved.Reason;
                }catch(Exception ex){status.Text=ex.Message;}
            },true));
            bar.Children.Add(Btn("Reset","ResetGameSettings",()=>{try{preview(config.ResetValues(doc,"quality"));}catch(Exception ex){status.Text=ex.Message;}}));
            bar.Children.Add(Btn("Import","ImportGamePreset",()=>{var file=new Microsoft.Win32.OpenFileDialog{Filter="NR Nexus (*.nrnexus.json)|*.nrnexus.json"};if(file.ShowDialog(dlg)==true)try{preview(config.ImportPreset(doc,file.FileName));}catch(Exception ex){status.Text=ex.Message;}}));
            bar.Children.Add(Btn("Export","ExportGamePreset",()=>{var file=new Microsoft.Win32.SaveFileDialog{Filter="NR Nexus (*.nrnexus.json)|*.nrnexus.json",AddExtension=true,DefaultExt=".nrnexus.json"};if(file.ShowDialog(dlg)==true)try{config.ExportPreset(doc,file.FileName,"quality");status.Text=T("Export");}catch(Exception ex){status.Text=ex.Message;}}));
            bar.Children.Add(Btn("Cancel","CloseGameSettings",()=>dlg.Close()));Row(root,bar,2);dlg.ShowDialog();
        }
        static void AutomationName(FrameworkElement control,string name){System.Windows.Automation.AutomationProperties.SetName(control,name);System.Windows.Automation.AutomationProperties.SetAutomationId(control,name);}
    }
}