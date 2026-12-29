using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using ShapePath = System.Windows.Shapes.Path;
using System.Windows.Shell;
using System.Windows.Threading;

namespace NexusSetup
{
    internal static class NnmEntry
    {
        internal static string[] RestartArgs { get; private set; }
        [STAThread]
        public static void Main(string[] args)
        {
            if(NnmSelfUpdate.TryHandle(ref args))return;
            RestartArgs=args.ToArray();
            string fixture=null,state=null,engine=null,offline=null,exe=null,profileRoot=null;
            bool privateRuntime=false,testPrivateVulkan=false;
            for(int i=0;i<args.Length;i++){
                string a=args[i];
                if(a=="--private-runtime"){privateRuntime=true;continue;} if(a=="--test-private-vulkan"){testPrivateVulkan=true;continue;}
                if(i+1>=args.Length)return;
                string v=args[++i];
                if(a=="--test-store")fixture=TestDirectory(v);
                else if(a=="--state-root")state=TestDirectory(v);
                else if(a=="--engine-root")engine=TestDirectory(v);
                else if(a=="--offline-assets")offline=TestDirectory(v);
                else if(a=="--profile-root")profileRoot=TestDirectory(v);
                else if(a=="--game")exe=Path.GetFullPath(v);
                else return;
            }
            if(testPrivateVulkan&&fixture==null)throw new ArgumentException("Private Vulkan test requires a contained test store."); if(state==null)state=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"NR Nexus Manager");
            Directory.CreateDirectory(state);
            var app=new Application();
            app.ShutdownMode=ShutdownMode.OnMainWindowClose;
            app.Run(new NnmWindow(state,fixture,engine,privateRuntime,offline,exe,profileRoot,testPrivateVulkan));
        }
        static string TestDirectory(string path)
        {
            string absolute=Path.GetFullPath(path);
            if(!absolute.StartsWith(@"D:\",StringComparison.OrdinalIgnoreCase)||!Directory.Exists(absolute))
                throw new ArgumentException("Test directories must already exist on D:.");
            return absolute;
        }
    }

    public sealed partial class NnmWindow : Window
    {
        static readonly Brush WindowBg=Paint("#10151A"), Panel=Paint("#20282F"), Surface=Paint("#283139"), Text=Paint("#F1F4F5"),
            Muted=Paint("#BBC3C9"), Accent=Paint("#45D9CC"), BorderBrushColor=Paint("#46525B");
        static Brush Paint(string value){var b=(SolidColorBrush)new BrushConverter().ConvertFromString(value);b.Freeze();return b;}
        readonly string stateRoot,fixture,engine,initialExe,profileRoot;
        string offlineAssets;
        readonly bool privateRuntime,testPrivateVulkan;
        NnmInstallService service;
        readonly NnmLanguage lang;
        List<GameEntry> games=new List<GameEntry>();
        readonly Dictionary<GameEntry,NnmGameTarget> targets=new Dictionary<GameEntry,NnmGameTarget>();
        readonly Dictionary<GameEntry,NnmInstallPlan> plans=new Dictionary<GameEntry,NnmInstallPlan>(); readonly Dictionary<GameEntry,TextBlock> wallStatus=new Dictionary<GameEntry,TextBlock>();
        NnmManifest manifest; bool manifestStartupAttempted;
        GameEntry selected;
        NnmGameTarget target;
        NnmInstallPlan plan;
        CancellationTokenSource cancel, inventoryCancel;
        int generation, wallGeneration, page; readonly SemaphoreSlim artworkSlots=new SemaphoreSlim(2);
        bool busy, loadingPlan;
        string lastError="", lastStep="";
        Grid layout,hero,card;
        StackPanel summary,components,controls,wall;
        Image heroImage;
        TextBlock heading,metadata,stateLabel,activity,downloadLabel,sourceLabel;
        TextBox search;
        ComboBox filter,languages,renderer;
        Button action,remove,configure,feedback,advanced,cancelButton,prev,next,managerUpdateButton;
        NnmAsset managerUpdate; bool managerUpdateChecking;
        CancellationTokenSource managerCheckCancel;
        ProgressBar progress;
        string query="";
        int filterIndex;
        string apiChoice="Auto",routeChoice=null,versionChoice=null;
        const double CaptionHeight=32, BadgeHeight=18;
        double coverWidth=100,coverHeight=150;
        int pageSize=10;
        string T(string key){return lang.T(key);}
        string Version{get{return FileVersionInfo.GetVersionInfo(typeof(NnmWindow).Assembly.Location).ProductVersion;}}
        public NnmWindow(string cache,string testStore,string engineRoot,bool runtimeOnly,string offline,string startExe,string profileOverride=null,bool privateVulkanTest=false)
        {
            stateRoot=cache;fixture=testStore;engine=engineRoot;privateRuntime=runtimeOnly;offlineAssets=offline;initialExe=startExe;profileRoot=profileOverride;testPrivateVulkan=privateVulkanTest;
            string languageFile=Path.Combine(stateRoot,"language.txt");
            lang=new NnmLanguage(File.Exists(languageFile)?File.ReadAllText(languageFile).Trim():null);
            service=NewService();
            Title="NR Nexus Manager";Name="NexusManager";Width=Math.Min(1280,SystemParameters.WorkArea.Width-16);Height=Math.Min(780,SystemParameters.WorkArea.Height-16);MinWidth=Math.Min(780,Width);MinHeight=Math.Min(620,Height);
            WindowStartupLocation=WindowStartupLocation.CenterScreen;FontFamily=new FontFamily("Segoe UI");FontSize=15;
            Background=WindowBg;Foreground=Text;WindowStyle=WindowStyle.None;ResizeMode=ResizeMode.CanResize;
            WindowChrome.SetWindowChrome(this,new WindowChrome{CaptionHeight=44,ResizeBorderThickness=new Thickness(6),CornerRadius=new CornerRadius(0),GlassFrameThickness=new Thickness(0)});
            Build(); SizeChanged+=(s,e)=>{if(hero!=null){hero.ColumnDefinitions[1].Width=new GridLength(ActualWidth<980?315:375);search.Width=ActualWidth<980?100:180;}};
            Loaded+=async(s,e)=>await Reload();
            Loaded+=async(s,e)=>await LoadDatabase();
            Loaded+=async(s,e)=>{if(!String.IsNullOrEmpty(NnmSelfUpdate.LastUpdateError))MessageBox.Show(this,NnmSelfUpdate.LastUpdateError,T("Manager update failed"),MessageBoxButton.OK,MessageBoxImage.Warning);await CheckManagerUpdate(false);};
            Closing+=(s,e)=>{if(busy){e.Cancel=true;if(cancel!=null)cancel.Cancel();}else if(cancel!=null)cancel.Cancel();if(inventoryCancel!=null)inventoryCancel.Cancel();if(managerCheckCancel!=null)managerCheckCancel.Cancel();};
            Activated+=async(s,e)=>{if(selected!=null && plan!=null && !busy&&!loadingPlan)await RefreshPlan(false);};
        }
        NnmInstallService NewService(){return new NnmInstallService(stateRoot,fixture,engine,privateRuntime,offlineAssets,testPrivateVulkan);}
        TextBlock Label(string text,double size=15,Brush color=null)
        {
            return new TextBlock{Text=text,FontSize=size,Foreground=color??Text,TextWrapping=TextWrapping.Wrap,VerticalAlignment=VerticalAlignment.Center};
        }
        Button Btn(string title,string id,Action click,bool primary=false)
        {
            var b=new Button{Content=T(title),Name=id,Padding=new Thickness(12,4,12,4),Margin=new Thickness(0,2,6,2),MinHeight=primary?34:30,VerticalAlignment=VerticalAlignment.Center,
                Foreground=primary?WindowBg:Text,Background=primary?Accent:Surface,BorderBrush=primary?Accent:BorderBrushColor,
                FontWeight=primary?FontWeights.SemiBold:FontWeights.Normal,Cursor=Cursors.Hand};
            AutomationProperties.SetName(b,T(title)); b.Template=ButtonTemplate();
            b.Click+=(s,e)=>click();WindowChrome.SetIsHitTestVisibleInChrome(b,true);return b;
        }
        ControlTemplate ButtonTemplate()
        {
            var template=new ControlTemplate(typeof(Button));
            var border=new FrameworkElementFactory(typeof(Border));border.SetValue(Border.CornerRadiusProperty,new CornerRadius(6));
            border.SetBinding(Border.BackgroundProperty,new System.Windows.Data.Binding("Background"){RelativeSource=System.Windows.Data.RelativeSource.TemplatedParent});
            border.SetBinding(Border.BorderBrushProperty,new System.Windows.Data.Binding("BorderBrush"){RelativeSource=System.Windows.Data.RelativeSource.TemplatedParent});
            border.SetBinding(Border.BorderThicknessProperty,new System.Windows.Data.Binding("BorderThickness"){RelativeSource=System.Windows.Data.RelativeSource.TemplatedParent});
            var content=new FrameworkElementFactory(typeof(ContentPresenter));
            content.SetValue(ContentPresenter.HorizontalAlignmentProperty,HorizontalAlignment.Center);content.SetValue(ContentPresenter.VerticalAlignmentProperty,VerticalAlignment.Center);
            content.SetBinding(ContentPresenter.MarginProperty,new System.Windows.Data.Binding("Padding"){RelativeSource=System.Windows.Data.RelativeSource.TemplatedParent});
            border.AppendChild(content);template.VisualTree=border;
            var disabled=new Trigger{Property=UIElement.IsEnabledProperty,Value=false};disabled.Setters.Add(new Setter(UIElement.OpacityProperty,.42));template.Triggers.Add(disabled);
            var hover=new Trigger{Property=UIElement.IsMouseOverProperty,Value=true};hover.Setters.Add(new Setter(UIElement.OpacityProperty,.86));template.Triggers.Add(hover);
            var focus=new Trigger{Property=UIElement.IsKeyboardFocusedProperty,Value=true};focus.Setters.Add(new Setter(Control.BorderBrushProperty,Accent));focus.Setters.Add(new Setter(Control.BorderThicknessProperty,new Thickness(2)));template.Triggers.Add(focus);
            return template;
        }
        Border Box(UIElement child,Brush color=null,double radius=12)
        {return new Border{Background=color??Panel,CornerRadius=new CornerRadius(radius),BorderBrush=BorderBrushColor,BorderThickness=new Thickness(1),Child=child};}
        static StackPanel Stack(bool horizontal=false){return new StackPanel{Orientation=horizontal?Orientation.Horizontal:Orientation.Vertical};}
        static void Row(Grid g,UIElement e,int r){Grid.SetRow(e,r);g.Children.Add(e);}
        static void Col(Grid g,UIElement e,int c){Grid.SetColumn(e,c);g.Children.Add(e);}
        ComboBox Combo(IEnumerable<string> items,string name)
        {
            var box=new ComboBox{Name=name,MinHeight=30,Margin=new Thickness(3,2,3,2),Padding=new Thickness(8,2,8,2),VerticalAlignment=VerticalAlignment.Center,Background=Surface,Foreground=Text,BorderBrush=BorderBrushColor,ItemsSource=items.ToArray()}; box.ItemContainerStyle=ComboItemStyle();box.Template=ComboTemplate();
            AutomationProperties.SetName(box,name);WindowChrome.SetIsHitTestVisibleInChrome(box,true);return box;
        }
        Style ComboItemStyle()
        {
            var style=new Style(typeof(ComboBoxItem));
            style.Setters.Add(new Setter(Control.ForegroundProperty,Text));style.Setters.Add(new Setter(Control.BackgroundProperty,Surface));style.Setters.Add(new Setter(Control.PaddingProperty,new Thickness(7,4,7,4)));
            var selectedItem=new Trigger{Property=ComboBoxItem.IsHighlightedProperty,Value=true};selectedItem.Setters.Add(new Setter(Control.BackgroundProperty,BorderBrushColor));style.Triggers.Add(selectedItem);return style;
        }
        ControlTemplate ComboTemplate()
        {
            var t=new ControlTemplate(typeof(ComboBox));var grid=new FrameworkElementFactory(typeof(Grid));
            var toggle=new FrameworkElementFactory(typeof(System.Windows.Controls.Primitives.ToggleButton));
            toggle.SetValue(FrameworkElement.NameProperty,"DropToggle");toggle.SetValue(Control.BackgroundProperty,Surface);
            toggle.SetValue(Control.ForegroundProperty,Text);toggle.SetValue(Control.BorderBrushProperty,BorderBrushColor);
            toggle.SetBinding(System.Windows.Controls.Primitives.ToggleButton.IsCheckedProperty,new System.Windows.Data.Binding("IsDropDownOpen"){RelativeSource=System.Windows.Data.RelativeSource.TemplatedParent,Mode=System.Windows.Data.BindingMode.TwoWay});
            var toggleTemplate=new ControlTemplate(typeof(System.Windows.Controls.Primitives.ToggleButton));
            var border=new FrameworkElementFactory(typeof(Border));border.SetValue(Border.BackgroundProperty,Surface);border.SetValue(Border.BorderBrushProperty,BorderBrushColor);border.SetValue(Border.BorderThicknessProperty,new Thickness(1));border.SetValue(Border.CornerRadiusProperty,new CornerRadius(4));
            var presenter=new FrameworkElementFactory(typeof(ContentPresenter));presenter.SetValue(ContentPresenter.MarginProperty,new Thickness(7,2,17,2));presenter.SetValue(ContentPresenter.VerticalAlignmentProperty,VerticalAlignment.Center);
            border.AppendChild(presenter);toggleTemplate.VisualTree=border;toggle.SetValue(Control.TemplateProperty,toggleTemplate);
            toggle.SetBinding(ContentControl.ContentProperty,new System.Windows.Data.Binding("SelectionBoxItem"){RelativeSource=System.Windows.Data.RelativeSource.TemplatedParent});grid.AppendChild(toggle);
            var glyph=new FrameworkElementFactory(typeof(TextBlock));glyph.SetValue(TextBlock.TextProperty,"⌄");glyph.SetValue(TextBlock.ForegroundProperty,Muted);glyph.SetValue(FrameworkElement.HorizontalAlignmentProperty,HorizontalAlignment.Right);glyph.SetValue(FrameworkElement.VerticalAlignmentProperty,VerticalAlignment.Center);glyph.SetValue(FrameworkElement.MarginProperty,new Thickness(0,0,6,0));glyph.SetValue(UIElement.IsHitTestVisibleProperty,false);grid.AppendChild(glyph);
            var popup=new FrameworkElementFactory(typeof(System.Windows.Controls.Primitives.Popup));popup.Name="PART_Popup";popup.SetValue(System.Windows.Controls.Primitives.Popup.PlacementProperty,System.Windows.Controls.Primitives.PlacementMode.Bottom);popup.SetValue(System.Windows.Controls.Primitives.Popup.AllowsTransparencyProperty,true);
            popup.SetBinding(System.Windows.Controls.Primitives.Popup.IsOpenProperty,new System.Windows.Data.Binding("IsDropDownOpen"){RelativeSource=System.Windows.Data.RelativeSource.TemplatedParent,Mode=System.Windows.Data.BindingMode.TwoWay});
            var popupBorder=new FrameworkElementFactory(typeof(Border));popupBorder.SetValue(Border.BackgroundProperty,Panel);popupBorder.SetValue(Border.BorderBrushProperty,BorderBrushColor);popupBorder.SetValue(Border.BorderThicknessProperty,new Thickness(1));popupBorder.SetBinding(FrameworkElement.MinWidthProperty,new System.Windows.Data.Binding("ActualWidth"){RelativeSource=System.Windows.Data.RelativeSource.TemplatedParent});
            var scroll=new FrameworkElementFactory(typeof(ScrollViewer));scroll.SetValue(FrameworkElement.MaxHeightProperty,320d);var items=new FrameworkElementFactory(typeof(ItemsPresenter));scroll.AppendChild(items);popupBorder.AppendChild(scroll);popup.AppendChild(popupBorder);grid.AppendChild(popup);t.VisualTree=grid;return t;
        }
        FrameworkElement Logo()
        {
            var p=new ShapePath{Data=Geometry.Parse("M16 62L68 114V220H16Z M16 20H62L224 182V220H194L16 42Z M172 20H224V162L172 110Z"),Fill=Text,Stretch=Stretch.Uniform,Width=28,Height=28};
            return p;
        }
        void Build()
        {
            layout=new Grid();layout.RowDefinitions.Add(new RowDefinition{Height=new GridLength(48)});
            layout.RowDefinitions.Add(new RowDefinition{Height=new GridLength(1,GridUnitType.Star)});
            layout.RowDefinitions.Add(new RowDefinition{Height=new GridLength(288)});
            layout.RowDefinitions.Add(new RowDefinition{Height=new GridLength(48)});Content=layout;
            var title=new Grid{Background=Panel};title.ColumnDefinitions.Add(new ColumnDefinition());title.ColumnDefinitions.Add(new ColumnDefinition{Width=GridLength.Auto});Row(layout,title,0);
            var brand=Stack(true);brand.Margin=new Thickness(17,0,0,0);brand.VerticalAlignment=VerticalAlignment.Center;brand.Children.Add(Logo());
            var name=Label("NR Nexus Manager",20);name.Margin=new Thickness(10,0,0,0);name.FontWeight=FontWeights.SemiBold;brand.Children.Add(name);Col(title,brand,0);
            var windowControls=Stack(true);windowControls.VerticalAlignment=VerticalAlignment.Center;var minimize=Btn("–","MinimizeWindow",()=>WindowState=WindowState.Minimized);AutomationProperties.SetName(minimize,"Minimize");windowControls.Children.Add(minimize);
            windowControls.Children.Add(Btn("□","MaximizeWindow",()=>WindowState=WindowState==WindowState.Maximized?WindowState.Normal:WindowState.Maximized));
            windowControls.Children.Add(Btn("×","CloseWindow",()=>Close()));Col(title,windowControls,1);
            hero=new Grid{Background=Paint("#18232B")};hero.ColumnDefinitions.Add(new ColumnDefinition());hero.ColumnDefinitions.Add(new ColumnDefinition{Width=new GridLength(375)});
            heroImage=new Image{Stretch=Stretch.UniformToFill,HorizontalAlignment=HorizontalAlignment.Stretch,VerticalAlignment=VerticalAlignment.Top};heroImage.ClipToBounds=true;Col(hero,heroImage,0);
            var shade=new LinearGradientBrush();shade.StartPoint=new Point(0,0.5);shade.EndPoint=new Point(1,0.5);
            shade.GradientStops.Add(new GradientStop(Color.FromArgb(248,9,14,18),0));shade.GradientStops.Add(new GradientStop(Color.FromArgb(130,9,14,18),.48));shade.GradientStops.Add(new GradientStop(Color.FromArgb(40,9,14,18),.7));
            var veil=new Border{Background=shade};Grid.SetColumnSpan(veil,2);hero.Children.Add(veil);Row(layout,hero,1);
            summary=Stack();summary.Margin=new Thickness(32);summary.VerticalAlignment=VerticalAlignment.Center;
            sourceLabel=Label("",16,Muted);heading=Label(T("Select a game"),42);heading.FontWeight=FontWeights.Bold;
            metadata=Label("",17,Muted);stateLabel=Label(T("Unknown"),16,Text);stateLabel.Margin=new Thickness(0,12,0,0);
            summary.Children.Add(sourceLabel);summary.Children.Add(heading);summary.Children.Add(metadata);summary.Children.Add(stateLabel);
            renderer=Combo(new string[0],"ChooseRenderer");renderer.Visibility=Visibility.Collapsed;renderer.SelectionChanged+=async(s,e)=>{var item=renderer.SelectedItem as NnmGameTarget;if(item!=null && item!=target)await ChooseTarget(item);};
            summary.Children.Add(renderer);Col(hero,summary,0);
            card=new Grid();card.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});card.RowDefinitions.Add(new RowDefinition());card.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});
            var header=new Grid();header.ColumnDefinitions.Add(new ColumnDefinition{Width=GridLength.Auto});header.ColumnDefinitions.Add(new ColumnDefinition());
            var opTitle=Label("NR Nexus",22);opTitle.FontWeight=FontWeights.SemiBold;Col(header,opTitle,0);
            compatibility=Btn("Compatibility","GameCompatibility",ShowCompatibility);
            compatibility.Content=Label(T("Compatibility"),13);compatibility.HorizontalAlignment=HorizontalAlignment.Right;
            compatibility.Margin=new Thickness(6,0,0,0);compatibility.IsEnabled=true;Col(header,compatibility,1);Row(card,header,0);
            components=Stack();components.Margin=new Thickness(0,6,0,4);
            var scroll=new ScrollViewer{Content=components,VerticalScrollBarVisibility=ScrollBarVisibility.Auto,HorizontalScrollBarVisibility=ScrollBarVisibility.Disabled};Row(card,scroll,1);
            controls=Stack();progress=new ProgressBar{Height=5,Visibility=Visibility.Collapsed,Foreground=Accent,Margin=new Thickness(0,4,0,2)};
            downloadLabel=Label(T("Download size")+": "+T("Unknown"),13,Muted);controls.Children.Add(downloadLabel);controls.Children.Add(progress);
            action=Btn("Install","InstallNexus",async()=>await Primary(),true);action.FontSize=19;action.MinHeight=40;action.IsEnabled=false;controls.Children.Add(action);
            var small=new WrapPanel();configure=Btn("Settings and presets","GameSettings",async()=>await OpenSettings());
            advanced=Btn("Advanced","AdvancedRoute",()=>Advanced());remove=Btn("Uninstall","UninstallNexus",async()=>await Operate("Uninstall"));cancelButton=Btn("Cancel","CancelOperation",()=>{if(cancel!=null)cancel.Cancel();});
            configure.IsEnabled=advanced.IsEnabled=remove.IsEnabled=false;cancelButton.Visibility=Visibility.Collapsed;
            small.Children.Add(configure);small.Children.Add(advanced);small.Children.Add(remove);small.Children.Add(cancelButton);controls.Children.Add(small);Row(card,controls,2);
            var installCard=Box(card,Paint("#F020282F"),16);installCard.Padding=new Thickness(18);installCard.Margin=new Thickness(14,16,22,16);Col(hero,installCard,1);
            var library=new Grid{Background=WindowBg};library.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});library.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});library.RowDefinitions.Add(new RowDefinition());Row(layout,library,2);
            var bar=new Grid{Margin=new Thickness(24,8,24,7)};bar.ColumnDefinitions.Add(new ColumnDefinition());bar.ColumnDefinitions.Add(new ColumnDefinition{Width=GridLength.Auto});Row(library,bar,0);
            var my=Label(T("My games"),22);my.FontWeight=FontWeights.SemiBold;Col(bar,my,0);
            var tools=Stack(true);tools.VerticalAlignment=VerticalAlignment.Center;search=new TextBox{Name="GameSearch",Text=query,Width=180,MinHeight=30,Padding=new Thickness(7,3,7,3),VerticalAlignment=VerticalAlignment.Center,Background=Surface,Foreground=Text,CaretBrush=Text,BorderBrush=BorderBrushColor,Margin=new Thickness(3,2,3,2),ToolTip=T("Search games")};
            AutomationProperties.SetName(search,T("Search games"));search.TextChanged+=(s,e)=>{query=search.Text;page=0;RenderWall();};
            filter=Combo(new[]{T("All games"),T("Installed"),T("Update available"),T("Needs attention")},"FilterGames");filter.SelectedIndex=filterIndex;
            filter.SelectionChanged+=(s,e)=>{filterIndex=filter.SelectedIndex;page=0;RenderWall();};tools.Children.Add(search);tools.Children.Add(filter);
            tools.Children.Add(Btn("Select game EXE","BrowseExe",Browse));tools.Children.Add(Btn("Refresh","RefreshGames",async()=>await Reload()));Col(bar,tools,1);
            var divider=new Border{Background=BorderBrushColor,Height=1,Margin=new Thickness(24,0,24,0)};Row(library,divider,1);
            var wallGrid=new Grid{Margin=new Thickness(18,4,18,8)};wallGrid.ColumnDefinitions.Add(new ColumnDefinition{Width=GridLength.Auto});wallGrid.ColumnDefinitions.Add(new ColumnDefinition());wallGrid.ColumnDefinitions.Add(new ColumnDefinition{Width=GridLength.Auto});
            prev=Btn("‹","PreviousGames",()=>{if(page>0){page--;RenderWall();}});next=Btn("›","NextGames",()=>{page++;RenderWall();});
            AutomationProperties.SetName(prev,"Previous games");AutomationProperties.SetName(next,"Next games");prev.VerticalAlignment=next.VerticalAlignment=VerticalAlignment.Center;Col(wallGrid,prev,0);Col(wallGrid,next,2);
            wall=Stack(true);wall.HorizontalAlignment=HorizontalAlignment.Center;var wallScroll=new ScrollViewer{Content=wall,HorizontalContentAlignment=HorizontalAlignment.Center,HorizontalScrollBarVisibility=ScrollBarVisibility.Disabled,VerticalScrollBarVisibility=ScrollBarVisibility.Disabled};Col(wallGrid,wallScroll,1);Row(library,wallGrid,2);
            var footer=new Grid{Background=Panel};footer.ColumnDefinitions.Add(new ColumnDefinition());footer.ColumnDefinitions.Add(new ColumnDefinition{Width=GridLength.Auto});
            activity=Label(T("Ready"),13,Muted);activity.Margin=new Thickness(18,0,8,0);Col(footer,activity,0);
            var options=Stack(true);options.VerticalAlignment=VerticalAlignment.Center;languages=Combo(NnmLanguage.Names,"ManagerLanguage");languages.SelectedIndex=Array.IndexOf(NnmLanguage.Codes,lang.Code);
            languages.SelectionChanged+=(s,e)=>{if(languages.SelectedIndex>=0&&!busy){lang.Set(NnmLanguage.Codes[languages.SelectedIndex]);File.WriteAllText(Path.Combine(stateRoot,"language.txt"),lang.Code);var oldImage=heroImage.Source;var oldChoices=renderer.ItemsSource;var oldSelected=renderer.SelectedItem;Build();RenderWall();heroImage.Source=oldImage;renderer.ItemsSource=oldChoices;renderer.SelectedItem=oldSelected;renderer.Visibility=renderer.Items.Count>1?Visibility.Visible:Visibility.Collapsed;ShowSelection();}};
            managerUpdateButton=Btn("Update Manager","UpdateManager",async()=>await PerformManagerUpdate(),true);options.Children.Add(managerUpdateButton);RefreshManagerUpdateButton();
            options.Children.Add(FooterLink("Wiki","OpenWiki","M2 3 L8 3 L11 5 L14 3 L20 3 L20 17 L14 17 L11 19 L8 17 L2 17 Z M11 5 L11 19",NnmFeedback.WikiUrl));
            options.Children.Add(FooterLink("Discord","OpenDiscord","M3 3 L19 3 L19 15 L11 15 L6 20 L6 15 L3 15 Z M7 8 L9 8 M13 8 L15 8",NnmFeedback.DiscordUrl));
            options.Children.Add(languages);options.Children.Add(Btn("Settings","ManagerSettings",ManagerSettings));feedback=Btn("Feedback","Feedback",ShowFeedback);options.Children.Add(feedback);Col(footer,options,1);Row(layout,footer,3); layout.SizeChanged+=(s,e)=>ResizeLibrary(e.NewSize.Width,e.NewSize.Height);
        }
        void ResizeLibrary(double width,double height)
        {
            double nextWidth=height<670?90:100;
            bool changed=coverWidth!=nextWidth;
            coverWidth=nextWidth;coverHeight=coverWidth*1.5;
            double libraryHeight=height<670?273:288;
            if(layout.RowDefinitions[2].Height.Value!=libraryHeight)layout.RowDefinitions[2].Height=new GridLength(libraryHeight);
            int count=Math.Max(2,Math.Min(12,(int)((width-120)/(coverWidth+12))));
            if(changed||count!=pageSize){pageSize=count;page=0;RenderWall();}
        }
        async Task Reload()
        {
            if(busy)return;if(inventoryCancel!=null)inventoryCancel.Cancel();
            activity.Text=T("Scanning libraries…");
            try{
                var found=await Task.Run(()=>NnmLibrary.Scan(fixture));
                var manual=games.Where(x=>x.Store=="Manual").ToList();games=found.Concat(manual).ToList();
                manifest=await Task.Run(()=>NnmManifest.Load(stateRoot,false));
                if(initialExe!=null&&!targets.Values.Any(x=>String.Equals(x.Exe,initialExe,StringComparison.OrdinalIgnoreCase))) {
                    var m=NnmLibrary.Manual(initialExe);
                    var storeGame=games.Where(x=>initialExe.StartsWith(System.IO.Path.GetFullPath(x.Root).TrimEnd('\\')+"\\",StringComparison.OrdinalIgnoreCase)).OrderByDescending(x=>x.Root.Length).FirstOrDefault();
                    if(storeGame!=null){m.Game=storeGame;games.Remove(storeGame);games.Insert(0,storeGame);}else games.Insert(0,m.Game);
                    targets[m.Game]=m;selected=m.Game;target=m;
                }
                page=0;RenderWall();activity.Text=games.Count+" "+T("My games");
                if(selected==null&&games.Count>0)await Select(games[0]);else if(selected!=null)await Select(selected); StartInventoryStatus(); if(manifest==null&&!manifestStartupAttempted&&fixture==null&&offlineAssets==null){manifestStartupAttempted=true;RefreshStartupManifest();}
            }catch(Exception ex){Error("Scanning libraries…",ex.Message);}
        }
        async void RefreshStartupManifest()
        {
            var refreshed=await Task.Run(()=>NnmManifest.Load(stateRoot,true));
            if(refreshed==null)return;
            manifest=refreshed;
            if(!busy&&!loadingPlan&&selected!=null){
                if(target==null)await Select(selected);else ShowSelection();
            }
        }
        string State(NnmInstallPlan p){return p==null?"Unknown":(p.State??"Unknown");}
        bool Installed(NnmInstallPlan p){var s=State(p).ToLowerInvariant();return s=="installed"||s=="current"||s=="updateavailable"||s=="update available"||s=="owned";}
        bool Attention(NnmInstallPlan p){var s=State(p).ToLowerInvariant();return s.Contains("pending")||s.Contains("conflict")||s.Contains("incomplete")||s.Contains("repair")||s.Contains("invalid")||s.Contains("rhi")||s.Contains("error")||s.Contains("external")||s.Contains("unsupported")||s.Contains("needschoice");}
        bool CanAct(NnmInstallPlan p){return new[]{"NotInstalled","Installed","UpdateAvailable","Incomplete","Pending"}.Contains(State(p));}
        string Known(string v){return String.IsNullOrWhiteSpace(v)?T("Unknown"):v;} string StateText(NnmInstallPlan p){switch(State(p)){case "NotInstalled":return T("Not installed");case "Installed":return T("Installed");case "UpdateAvailable":return T("Update available");case "RhiManaged":return T("Managed by RHI");case "NeedsChoice":return T("Choose renderer");case "Pending":return T("Recover");case "Incomplete":return T("Repair");case "Conflict":case "External":case "Unsupported":return T("Needs attention");default:return T("Unknown");}}
        bool UpdateAvailable(NnmInstallPlan p){return State(p).ToLowerInvariant().Contains("update");}
        BitmapSource ReadArtwork(GameEntry game,bool hero,int width,Func<bool> current){artworkSlots.Wait();try{if(!current())return null;return NnmLibrary.Artwork(game,hero,width,stateRoot,fixture==null);}finally{artworkSlots.Release();}}
        string CardStatus(NnmInstallPlan p){return p==null?T("Unknown"):StateText(p)+(String.IsNullOrEmpty(p.Architecture)?"":" · "+p.Architecture);}
        void RenderWall()
        {
            if(wall==null)return;
            int serial=++wallGeneration;wall.Children.Clear();wallStatus.Clear();
            var list=games.Where(g=>String.IsNullOrEmpty(query)||g.Name.IndexOf(query,StringComparison.CurrentCultureIgnoreCase)>=0).Where(g=>{
                NnmInstallPlan p;plans.TryGetValue(g,out p);return filterIndex<=0||filterIndex==1&&Installed(p)||filterIndex==2&&UpdateAvailable(p)||filterIndex==3&&Attention(p);
            }).ToList();
            if(page*pageSize>=list.Count)page=Math.Max(0,(list.Count-1)/pageSize);prev.IsEnabled=page>0;next.IsEnabled=(page+1)*pageSize<list.Count;
            foreach(var game in list.Skip(page*pageSize).Take(pageSize)){
                var grid=new Grid{Width=coverWidth,Height=coverHeight+CaptionHeight+BadgeHeight};grid.RowDefinitions.Add(new RowDefinition{Height=new GridLength(coverHeight)});grid.RowDefinitions.Add(new RowDefinition{Height=new GridLength(CaptionHeight)});grid.RowDefinitions.Add(new RowDefinition{Height=new GridLength(BadgeHeight)});
                var cover=new Image{Stretch=Stretch.Uniform,HorizontalAlignment=HorizontalAlignment.Center,VerticalAlignment=VerticalAlignment.Center};Row(grid,cover,0);
                var placeholder=Label(game.Name,21,Muted);placeholder.TextAlignment=TextAlignment.Center;placeholder.Margin=new Thickness(12);Row(grid,placeholder,0);
                var caption=Label(game.Name,12);caption.TextTrimming=TextTrimming.CharacterEllipsis;caption.LineHeight=15;caption.LineStackingStrategy=LineStackingStrategy.BlockLineHeight;caption.MaxHeight=CaptionHeight;caption.Margin=new Thickness(6,0,6,0);caption.ToolTip=game.Name;Row(grid,caption,1);
                NnmInstallPlan gp;plans.TryGetValue(game,out gp);var badge=Label(CardStatus(gp),11,Muted);badge.TextWrapping=TextWrapping.NoWrap;badge.TextTrimming=TextTrimming.CharacterEllipsis;badge.Margin=new Thickness(6,0,6,0);badge.SetBinding(FrameworkElement.ToolTipProperty,new System.Windows.Data.Binding("Text"){Source=badge});Row(grid,badge,2);wallStatus[game]=badge;
                double outline=game==selected?2:1;var frame=Box(grid,Panel,9);frame.BorderBrush=game==selected?Accent:BorderBrushColor;frame.BorderThickness=new Thickness(outline);
                grid.Clip=new RectangleGeometry(new Rect(0,0,grid.Width,grid.Height),9-outline,9-outline);
                var button=new Button{Content=frame,Margin=new Thickness(4),Padding=new Thickness(0),Background=WindowBg,BorderThickness=new Thickness(0),Cursor=Cursors.Hand};
                button.Template=ButtonTemplate();AutomationProperties.SetName(button,game.Name);button.Click+=async(s,e)=>await Select(game);wall.Children.Add(button);
                Task.Run(()=>ReadArtwork(game,false,320,()=>serial==wallGeneration)).ContinueWith(t=>Dispatcher.BeginInvoke(new Action(()=>{
                    if(serial==wallGeneration&&t.Status==TaskStatus.RanToCompletion&&t.Result!=null){cover.Source=t.Result;placeholder.Visibility=Visibility.Collapsed;}
                })));
            }
        }
        async Task Select(GameEntry game)
        {
            if(busy)return;
            selected=game;target=null;plan=null;apiChoice="Auto";routeChoice=null;lastStep="";lastError="";
            if(cancel!=null)cancel.Cancel();int n=++generation;RenderWall();ShowSelection();
            heroImage.Source=null; var art=Task.Run(()=>ReadArtwork(game,true,1600,()=>selected==game)).ContinueWith(t=>Dispatcher.BeginInvoke(new Action(()=>{if(selected==game&&t.Status==TaskStatus.RanToCompletion)heroImage.Source=t.Result;})));
            NnmGameTarget manual;
            List<NnmGameTarget> choices;
            if(targets.TryGetValue(game,out manual))choices=new List<NnmGameTarget>{manual};
            else choices=await Task.Run(()=>{
                return NnmLibrary.Candidates(game,manifest);
            });
            if(n!=generation)return;
            renderer.ItemsSource=choices;renderer.Visibility=choices.Count>1?Visibility.Visible:Visibility.Collapsed;
            if(choices.Count==1)await ChooseTarget(choices[0]);
            else if(choices.Count>1){metadata.Text=T("Choose renderer");renderer.SelectedIndex=-1;}
            else{metadata.Text=T("Select game EXE");}
        }
        async Task ChooseTarget(NnmGameTarget value)
        {
            target=value;apiChoice=value.Api;targets[selected]=value;await RefreshPlan(true);
        }
        async void StartInventoryStatus(){
            if(inventoryCancel!=null)inventoryCancel.Cancel();inventoryCancel=new CancellationTokenSource();var token=inventoryCancel.Token;var list=games.Where(g=>g!=selected).ToArray();
            foreach(var g in list){if(token.IsCancellationRequested||busy)return;try{var candidates=await Task.Run(()=>NnmLibrary.Candidates(g,manifest),token);if(token.IsCancellationRequested||busy)return;if(candidates.Count!=1)continue;var row=await Task.Run(()=>service.Status(candidates[0].Exe,null,token),token);if(token.IsCancellationRequested||busy)return;if(row.Plan!=null){plans[g]=row.Plan;if(filterIndex>0)RenderWall();else{TextBlock badge;if(wallStatus.TryGetValue(g,out badge))badge.Text=CardStatus(row.Plan);}}}catch(OperationCanceledException){return;}catch(Exception){/* No verified status for this game; selection can retry. */}}
        }
        void Browse()
        {
            if(busy)return;
            var dialog=new Microsoft.Win32.OpenFileDialog{Filter="Windows executable (*.exe)|*.exe",CheckFileExists=true};
            if(dialog.ShowDialog(this)==true){
                var m=NnmLibrary.Manual(dialog.FileName);var known=games.Where(x=>m.Exe.StartsWith(System.IO.Path.GetFullPath(x.Root).TrimEnd('\\')+"\\",StringComparison.OrdinalIgnoreCase)).OrderByDescending(x=>x.Root.Length).FirstOrDefault(); if(known!=null){m.Game=known;games.Remove(known);}games.Insert(0,m.Game);targets[m.Game]=m;page=0;var _=Select(m.Game);
            }
        }
        void ShowSelection()
        {
            RefreshManagerUpdateButton();
            compatibility.IsEnabled=true;
            if(selected==null){heading.Text=T("Select a game");return;}
            heading.Text=selected.Name;sourceLabel.Text=selected.Store;
            metadata.Text=plan==null?(target==null?T("Choose renderer"):T("Preparing…")):
                T("Original API")+": "+Known(plan.OriginalApi)+"   →   "+T("Effective API")+": "+Known(plan.EffectiveApi)+"\n"+plan.Architecture+"  ·  "+T("Engine")+": "+(manifest==null?T("Unknown"):(manifest.Engine(selected)??T("Unknown")));
            metadata.ToolTip=manifest==null?null:manifest.SourceHint(selected);
            bool gameRunning=target!=null&&IsRunning(target.Exe,Value(plan==null?null:plan.Raw,"carrierConfig"));stateLabel.Text=(plan==null?T("Unknown"):StateText(plan)+"  "+plan.Version)+(gameRunning?"  ·  "+T("Running"):"");
            components.Children.Clear();
            if(plan!=null){
                foreach(var item in plan.Assets??new List<NnmAssetPlan>()) {
                    string name=item.Name;
                    string component=name.EndsWith("-manifest.json",StringComparison.OrdinalIgnoreCase)?"NR Nexus · Manifest":
                        name.StartsWith("Bridge-Nexus",StringComparison.OrdinalIgnoreCase)?"NR Nexus Bridge":
                        name.StartsWith("ReShade_Setup",StringComparison.OrdinalIgnoreCase)?"ReShade":
                        name.IndexOf("Nexus",StringComparison.OrdinalIgnoreCase)>=0?"NR Nexus · "+T("Runtime"):name;
                    var l=Label(component+"   "+T(item.Status)+(item.DownloadBytes>0?"  "+FormatBytes(item.DownloadBytes):""),13);l.ToolTip=name;l.Margin=new Thickness(8,4,8,4);components.Children.Add(Box(l,Surface,6));
                }
                var graphics=plan.Raw.Obj("inspection").Obj("graphicsPlan");
                if(graphics.Str("action")=="reuse"){
                    var existing=Label(plan.Route+"   "+T("Reuse"),13);existing.ToolTip=graphics.Str("message");existing.Margin=new Thickness(8,4,8,4);components.Children.Add(Box(existing,Surface,6));
                }
                if(Installed(plan)&&plan.Assets.Count==0){
                    var installed=Label("NR Nexus   "+T("Installed")+"  "+plan.InstalledVersion,13);installed.Margin=new Thickness(8,4,8,4);components.Children.Add(Box(installed,Surface,6));
                }
                components.Children.Add(Label(T("Startup")+": "+T(plan.Startup),13,Muted));
                if(!String.IsNullOrWhiteSpace(plan.Reason))components.Children.Add(Label(T(plan.Reason),13,Muted));
            }else foreach(string c in new[]{"ReShade","NR Nexus",T("Runtime")}){var item=Label(c+"  ·  "+T("Unknown"),14,Muted);item.Margin=new Thickness(10,8,10,8);var plate=Box(item,Surface,7);plate.Margin=new Thickness(0,3,0,3);components.Children.Add(plate);}
            if(!String.IsNullOrWhiteSpace(lastError)){components.Children.Add(Label(T("Error")+": "+lastError,13,Muted));components.Children.Add(Btn("Feedback","FailureFeedback",ShowFeedback));}
            downloadLabel.Text=T("Download size")+": "+(plan==null?T("Unknown"):FormatBytes(plan.RequiredBytes));
            string s=plan==null?"Install":State(plan)=="RhiManaged"?"Managed by RHI":State(plan)=="Pending"?"Recover":State(plan)=="Incomplete"?"Repair":UpdateAvailable(plan)?"Update":Installed(plan)?"Launch":"Install";
            action.Content=T(s);AutomationProperties.SetName(action,T(s));action.IsEnabled=!busy&&!loadingPlan&&!gameRunning&&plan!=null&&CanAct(plan);
            remove.IsEnabled=!busy&&!gameRunning&&Installed(plan);configure.IsEnabled=!busy&&target!=null&&State(plan)!="RhiManaged";advanced.IsEnabled=!busy&&target!=null&&State(plan)!="RhiManaged";cancelButton.Visibility=busy||loadingPlan?Visibility.Visible:Visibility.Collapsed;
        }
        string FormatBytes(object bytes)
        {
            if(bytes==null)return T("Unknown");double n;
            if(!Double.TryParse(Convert.ToString(bytes,CultureInfo.InvariantCulture),NumberStyles.Any,CultureInfo.InvariantCulture,out n)||n<0)return T("Unknown");
            return n>=1024*1024?(n/1024/1024).ToString("0.0")+" MB":n>=1024?(n/1024).ToString("0.0")+" KB":n+" B";
        }
        async Task RefreshPlan(bool showProgress)
        {
            if(target==null||busy)return;
            if(cancel!=null)cancel.Cancel();var local=new CancellationTokenSource();cancel=local;
            int n=++generation;var pick=target;string api=apiChoice,route=routeChoice,version=versionChoice;
            loadingPlan=true;plan=null;ShowSelection();if(showProgress)activity.Text=T("Preparing…");
            try{
                var result=await Task.Run(()=>service.Plan(pick.Exe,version,api,route,p=>Progress(n,p),local.Token));
                if(n!=generation||local.IsCancellationRequested)return;
                plan=result;plans[selected]=result;activity.Text=T("Ready");RenderWall();
            }catch(OperationCanceledException){}catch(Exception ex){if(n==generation)Error("Preparing…",ex.Message);}
            finally{if(n==generation){loadingPlan=false;progress.Visibility=Visibility.Collapsed;ShowSelection();}}
        }
        void Progress(int n,NnmInstallProgress p)
        {
            Dispatcher.BeginInvoke(new Action(()=>{
                if(n!=generation)return;activity.Text=T(p.Phase)+(String.IsNullOrEmpty(p.Item)?"":" · "+p.Item);
                progress.Visibility=Visibility.Visible;progress.IsIndeterminate=p.Total<=0;
                if(p.Total>0){progress.Maximum=p.Total;progress.Value=Math.Min(p.Bytes,p.Total);}
            }));
        }
        async Task Primary()
        {
            if(plan==null)return;
            if(Installed(plan)&&!UpdateAvailable(plan)&&!Attention(plan))await Operate("Launch");
            else if(State(plan)=="Pending")await Operate("Recover"); else if(State(plan)=="Incomplete")await Operate("Install");
            else await Operate(UpdateAvailable(plan)?"Update":"Install");
        }
        async Task Operate(string operation)
        {
            if(busy||plan==null)return;
            var approved=plan;
            if(operation!="Launch"){
                string detail=selected.Name+"\n"+approved.OriginalApi+" → "+approved.EffectiveApi+" / "+approved.Architecture+"\n"+
                    T("Download size")+": "+FormatBytes(approved.RequiredBytes)+"\n"+String.Join("\n",(approved.Assets??new List<NnmAssetPlan>()).Select(x=>x.Name+"  "+T(x.Status)))+"\n"+approved.Reason;
                if(MessageBox.Show(this,detail,T(operation),MessageBoxButton.OKCancel,MessageBoxImage.Question)!=MessageBoxResult.OK)return;
            }
            bool completed=false;lastError="";busy=true;if(inventoryCancel!=null)inventoryCancel.Cancel();cancel=new CancellationTokenSource();int n=++generation;cancelButton.Visibility=Visibility.Visible;ShowSelection();
            try{
                NnmInstallResult result=await Task.Run(()=>operation=="Launch"?service.Launch(approved,p=>Progress(n,p),cancel.Token):service.Execute(approved,operation,p=>Progress(n,p),cancel.Token));
                if(result.Status=="NeedsConfirmation"){
                    string detail=T("This add-on directory may be shared with other games. Continue?")+"\n"+Value(result.Raw,"addonDir")+"\n"+Value(result.Raw,"config");
                    string shared=Value(result.Raw,"token");
                    if(!String.IsNullOrEmpty(shared)&&MessageBox.Show(this,detail,T("Confirm"),MessageBoxButton.OKCancel,MessageBoxImage.Question,MessageBoxResult.Cancel)==MessageBoxResult.OK)
                        result=await Task.Run(()=>service.Execute(approved,operation,p=>Progress(n,p),cancel.Token,shared));
                    else result=null;
                }
                if(result==null)activity.Text=T("Cancel");else if(!result.Success)Error(operation,result.Reason??result.Status);else {completed=true;activity.Text=T(result.Status??"Ready");}
            }catch(OperationCanceledException){activity.Text=T("Cancel");}catch(Exception ex){Error(operation,ex.Message);}
            finally{busy=false;cancelButton.Visibility=Visibility.Collapsed;progress.Visibility=Visibility.Collapsed;} await RefreshPlan(false); if(!completed&&!String.IsNullOrWhiteSpace(lastError))activity.Text=T("Error")+": "+lastError;else if(completed&&operation=="Launch")activity.Text=T("Launched");else if(completed&&operation=="Uninstall")activity.Text=T("Not installed"); if(completed&&(operation=="Install"||operation=="Update"))await ReviewPendingConfig();
        }
        void Error(string step,string reason){lastStep=step;lastError=reason??"";activity.Text=T("Error")+": "+lastError;activity.ToolTip=lastError;}
        void Advanced()
        {
            if(target==null)return;
            var dlg=Dialog(T("Advanced"),520,500);var panel=Stack();panel.Margin=new Thickness(18);dlg.Content=panel;
            panel.Children.Add(Label(T("Choose renderer"),16));var api=Combo(new[]{"Auto","D3D9","D3D10","D3D11","D3D12","OpenGL","Vulkan"},"ApiChoice");api.SelectedItem=apiChoice;panel.Children.Add(api);
            panel.Children.Add(Label(T("Components"),16));var routes=Combo(new[]{"Auto","dgvoodoo-dx11","dgvoodoo-dx12","dgvoodoo-glide-dx11","dgvoodoo-glide-dx12","d3d8to9","dxvk-dx8","dgvoodoo-dx9-dx11","dgvoodoo-dx9-dx12"},"RouteChoice");routes.SelectedItem=routeChoice??"Auto";panel.Children.Add(routes);
            panel.Children.Add(Label(T("Version"),16));var version=new TextBox{Text=versionChoice??"",Margin=new Thickness(3),MinHeight=30};panel.Children.Add(version);
            panel.Children.Add(Btn("Confirm","ConfirmAdvanced",async()=>{apiChoice=(string)api.SelectedItem??"Auto";routeChoice=(string)routes.SelectedItem;routeChoice=routeChoice=="Auto"?null:routeChoice;if(routeChoice!=null)apiChoice="Auto";versionChoice=String.IsNullOrWhiteSpace(version.Text)?null:version.Text.Trim();dlg.Close();await RefreshPlan(true);},true));
            dlg.ShowDialog();
        }
        Window Dialog(string title,double width,double height)
        {return new Window{Title=title,Owner=this,Width=Math.Min(width,SystemParameters.WorkArea.Width-24),Height=Math.Min(height,SystemParameters.WorkArea.Height-32),MaxWidth=SystemParameters.WorkArea.Width-16,MaxHeight=SystemParameters.WorkArea.Height-16,MinWidth=360,MinHeight=300,WindowStartupLocation=WindowStartupLocation.CenterOwner,Background=WindowBg,Foreground=Text,FontFamily=FontFamily,FontSize=14};}
        void RefreshManagerUpdateButton()
        {
            if(managerUpdateButton==null)return;
            managerUpdateButton.Visibility=managerUpdate==null?Visibility.Collapsed:Visibility.Visible;
            managerUpdateButton.IsEnabled=managerUpdate!=null&&!busy&&!managerUpdateChecking;
            if(managerUpdate!=null){
                managerUpdateButton.Content=T("Update Manager")+" "+managerUpdate.Version;
                managerUpdateButton.ToolTip=T("Manager update available")+" · "+FormatBytes(managerUpdate.Bytes);
            }
        }
        async Task CheckManagerUpdate(bool manual)
        {
            if(managerUpdateChecking||busy)return;
            managerUpdateChecking=true;RefreshManagerUpdateButton();
            var check=new CancellationTokenSource();managerCheckCancel=check;
            try{
                var assets=new NnmAssets(stateRoot,manual&&fixture==null?null:offlineAssets,fixture!=null);
                managerUpdate=await Task.Run(()=>assets.ManagerUpdate(Version,check.Token));
                if(manual)activity.Text=managerUpdate==null?T("No newer Manager version"):T("Manager update available")+" "+managerUpdate.Version;
            }catch(OperationCanceledException){}
            catch(Exception ex){if(manual){activity.Text=T("Manager update check failed");activity.ToolTip=ex.Message;}}
            finally{managerUpdateChecking=false;RefreshManagerUpdateButton();if(managerCheckCancel==check)managerCheckCancel=null;check.Dispose();}
        }
        async Task PerformManagerUpdate()
        {
            if(busy||managerUpdateChecking||managerUpdate==null)return;
            var approved=managerUpdate;
            string detail=T("Download the verified Manager update and restart?")+"\n"+Version+" → "+approved.Version+"\n"+FormatBytes(approved.Bytes);
            if(MessageBox.Show(this,detail,T("Manager update available"),MessageBoxButton.OKCancel,MessageBoxImage.Question)!=MessageBoxResult.OK)return;
            if(inventoryCancel!=null)inventoryCancel.Cancel();if(cancel!=null)cancel.Cancel();
            busy=true;loadingPlan=false;cancel=new CancellationTokenSource();var token=cancel.Token;int n=++generation;bool restartScheduled=false;ShowSelection();
            try{
                var assets=new NnmAssets(stateRoot,fixture==null?null:offlineAssets,fixture!=null);
                await Task.Run(()=>{
                    string next=assets.Acquire(approved,p=>Progress(n,p),token);
                    token.ThrowIfCancellationRequested();
                    NnmSelfUpdate.StageAndStart(typeof(NnmWindow).Assembly.Location,next,approved.Sha256,approved.Version,NnmEntry.RestartArgs??Environment.GetCommandLineArgs().Skip(1).ToArray());
                });
                restartScheduled=true;busy=false;Close();
            }catch(OperationCanceledException){activity.Text=T("Cancel");}
            catch(Exception ex){activity.Text=T("Manager update failed");MessageBox.Show(this,ex.Message,T("Manager update failed"),MessageBoxButton.OK,MessageBoxImage.Warning);}
            finally{busy=false;if(!restartScheduled){progress.Visibility=Visibility.Collapsed;ShowSelection();}}
        }
        void ManagerSettings()
        {
            if(busy)return;
            var dlg=Dialog(T("Settings"),470,400);var p=Stack();p.Margin=new Thickness(18);
            dlg.Content=new ScrollViewer{Content=p,VerticalScrollBarVisibility=ScrollBarVisibility.Auto,HorizontalScrollBarVisibility=ScrollBarVisibility.Disabled};
            p.Children.Add(Label("NR Nexus Manager "+Version,14,Muted));
            var checkUpdate=Btn("Check for Manager updates","CheckManagerUpdate",async()=>{dlg.Close();await CheckManagerUpdate(true);});checkUpdate.IsEnabled=!busy&&!managerUpdateChecking;p.Children.Add(checkUpdate);
            p.Children.Add(Label(T("Offline assets")+": "+(offlineAssets??T("Unknown")),14));
            p.Children.Add(Btn("Offline assets","ChooseOfflineAssets",()=>{using(var picker=new System.Windows.Forms.FolderBrowserDialog()){if(picker.ShowDialog()==System.Windows.Forms.DialogResult.OK){offlineAssets=picker.SelectedPath;service=NewService();dlg.Close();var _=RefreshPlan(true);}}}));
            p.Children.Add(Label("RHI manifest · GPL-3.0 · "+(manifest==null?T("Unknown"):manifest.Version),14,Muted));
            p.Children.Add(Btn("Refresh","RefreshManifest",async()=>{manifest=await Task.Run(()=>NnmManifest.Load(stateRoot,true));dlg.Close();if(selected!=null)await Select(selected);}));
            if(database!=null&&database.Notices!=null)p.Children.Add(Btn("Database licenses","ManagerDatabaseLicenses",()=>ShowDatabaseLicenses(dlg)));
            p.Children.Add(Btn("Close","CloseSettings",()=>dlg.Close()));dlg.ShowDialog();
        }
        Button FooterLink(string title,string id,string geometry,string url)
        {
            var button=Btn(title,id,()=>Process.Start(url));
            button.ToolTip=T(title);
            button.Content=new ShapePath{Data=Geometry.Parse(geometry),Stroke=Text,StrokeThickness=1.6,Width=17,Height=17,Stretch=Stretch.Uniform};
            button.Padding=new Thickness(7,4,7,4);
            return button;
        }
        void ShowFeedback()
        {
            var dlg=Dialog(T("Feedback"),680,570);var grid=new Grid{Margin=new Thickness(18)};grid.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});grid.RowDefinitions.Add(new RowDefinition());grid.RowDefinitions.Add(new RowDefinition{Height=GridLength.Auto});dlg.Content=grid; Row(grid,Label(T("Review and edit the report before sharing. Nothing is uploaded automatically.")+"\n"+T("Review attachments and save the ZIP locally. Attach it yourself in GitHub or Discord."),13,Muted),0);
            var fields=new Dictionary<string,string>{{"Category","Game compatibility"},{"Game",selected==null?"":selected.Name},{"Manager version",Version},{"Add-on version",plan==null?"":plan.Version},{"Original API",plan==null?"":plan.OriginalApi},{"Effective API",plan==null?"":plan.EffectiveApi},{"Architecture",plan==null?"":plan.Architecture},{"Route",plan==null?"":plan.Route},{"Host",plan==null?"":Value(plan.Raw,"hostSource")},{"Converter",plan==null?"":String.Join(", ",plan.Assets.Where(a=>a.Name.IndexOf("dgVoodoo",StringComparison.OrdinalIgnoreCase)>=0||a.Name.IndexOf("dxvk",StringComparison.OrdinalIgnoreCase)>=0||a.Name.IndexOf("d3d8to9",StringComparison.OrdinalIgnoreCase)>=0).Select(a=>a.Name))},{"Step",lastStep},{"Error",lastError}};
            var preview=new TextBox{Name="FeedbackPreview",Text=NnmFeedback.Preview(fields),AcceptsReturn=true,Background=Surface,Foreground=Text,CaretBrush=Text,BorderBrush=BorderBrushColor,Padding=new Thickness(8),TextWrapping=TextWrapping.Wrap,VerticalScrollBarVisibility=ScrollBarVisibility.Auto};
            var tabs=new TabControl{Background=Panel,BorderBrush=BorderBrushColor};
            tabs.Items.Add(new TabItem{Header=T("Report"),Content=preview});
            var attachments=NnmFeedback.Collect(target==null?null:target.Exe,Value(plan==null?null:plan.Raw,"config"),Value(plan==null?null:plan.Raw,"sourceConfig"),Value(plan==null?null:plan.Raw,"carrierConfig"));
            var selectedAttachments=new HashSet<NnmFeedback.Attachment>();
            foreach(var attachment in attachments){
                var pane=new DockPanel();
                var include=new CheckBox{Content=T("Include in ZIP"),Foreground=Text,Margin=new Thickness(8),IsChecked=false};
                include.Checked+=(sender,args)=>selectedAttachments.Add(attachment);
                include.Unchecked+=(sender,args)=>selectedAttachments.Remove(attachment);
                DockPanel.SetDock(include,Dock.Top);pane.Children.Add(include);
                pane.Children.Add(new TextBox{Text=attachment.Content,IsReadOnly=true,AcceptsReturn=true,Background=Surface,Foreground=Text,TextWrapping=TextWrapping.Wrap,VerticalScrollBarVisibility=ScrollBarVisibility.Auto});
                tabs.Items.Add(new TabItem{Header=attachment.Name,Content=pane});
            }
            Row(grid,tabs,1);var bar=new WrapPanel();
            bar.Children.Add(Btn("Copy","CopyFeedback",()=>{preview.Text=NnmFeedback.Redact(preview.Text);Clipboard.SetText(preview.Text);}));
            bar.Children.Add(Btn("Save ZIP","SaveFeedbackZip",()=>{
                var picker=new Microsoft.Win32.SaveFileDialog{Filter="ZIP (*.zip)|*.zip",FileName="Nexus-feedback.zip",DefaultExt=".zip"};
                if(picker.ShowDialog(dlg)!=true)return;
                try{
                    preview.Text=NnmFeedback.Redact(preview.Text);
                    NnmFeedback.SaveZip(picker.FileName,preview.Text,attachments.Where(selectedAttachments.Contains));
                    Process.Start("explorer.exe","/select,\""+picker.FileName+"\"");
                }catch(Exception ex){MessageBox.Show(dlg,NnmFeedback.Redact(ex.Message),T("Error"),MessageBoxButton.OK,MessageBoxImage.Error);}
            },true));
            bar.Children.Add(Btn("Open issue draft","OpenIssueDraft",()=>Process.Start(NnmFeedback.IssueUrl)));
            bar.Children.Add(Btn("Discord","OpenFeedbackDiscord",()=>Process.Start(NnmFeedback.DiscordUrl)));
            if(selected!=null)bar.Children.Add(Btn("Submit compatibility report","FeedbackCompatibilityReport",()=>EditCompatibilityReport(dlg)));
            bar.Children.Add(Btn("Close","CloseFeedback",()=>dlg.Close()));Row(grid,bar,2);dlg.ShowDialog();
        }
    }
}
