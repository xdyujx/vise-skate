# vise-skate setup wizard (WPF, Windows PowerShell 5.1 or PowerShell 7; no extra modules). Start it with "Setup - Player.cmd" or "Setup - Developer.cmd".
#
# Two modes:
#   Player (default; "Setup - Player.cmd"): for a release folder whose bin\ holds the prebuilt plugin. Welcome -> Your games (GTA VI
#   folder, Skate 3 disc, larp folder; the rest under Advanced) -> Downloads -> Install (setup.ps1 -Mode Player: no
#   compilers) -> Done. Downloads (both modes, before the run): a card per external file the chosen options need
#   (downloads.json: what, why, licence, links, pinned version); Download / Open link / "I have it..." stage it in
#   downloads\ and check it (tools\setup-checks.ps1); Start stays blocked until every needed one is verified.
#   In a source checkout without bin\ it says the binaries must be built and offers the developer setup.
#   Developer ("Setup - Developer.cmd", or the Welcome page's button): every setting, the options, the full build:
#   Welcome -> Paths (every setting of setup.config.ps1: Browse / Auto buttons, live check per row, the same checks as
#   setup.ps1 -CheckOnly: tools\setup-checks.ps1) -> Options (what to run) -> Downloads -> Run (setup.ps1 -Protocol in a child
#   process; its '##VS' progress lines drive the bars, the step list and the live log; Cancel kills the whole process
#   tree, Retry reruns from the failed step with -From) -> Done (summary, open the log / folders).
#
#   .\setup-gui.ps1 [-Mode Player|Dev] [-Dev]   the mode to start in (default Player)
#   .\setup-gui.ps1 [-Config <file>]   the configuration to read / write (default setup.config.ps1 beside this script)
#   .\setup-gui.ps1 -Demo [-DemoFailAt <step id>]   preview: the Run page plays tools\setup-demo.ps1 (fake steps, same
#                                       protocol and streaming path); nothing is written, built or installed
#   .\setup-gui.ps1 -Screenshot [-ScreenshotDir <dir>]   renders the pages (Paths, Options, Run in demo state, Done) to
#                                       PNG files with RenderTargetBitmap, off screen, then exits (implies -Demo)
#   .\setup-gui.ps1 -NoShow             builds the window and every page without showing it, checks the named
#                                       controls, prints a report and exits (a test)
# ASCII only (Windows PowerShell 5.1 reads BOM-less scripts as ANSI): glyphs are XML entities or [char] codes.
param(
    [string]$Config = '', [switch]$Demo, [string]$DemoFailAt = '', [switch]$Screenshot, [string]$ScreenshotDir = '',
    [switch]$NoShow, [ValidateSet('', 'Player', 'Dev')][string]$Mode = '', [switch]$Dev
)
$ErrorActionPreference = 'Stop'
$Repo = $PSScriptRoot

# The launchers start this with a hidden console: an unhandled error would close it without a trace. Write it to
# setup-gui-error.log next to this script and show it in a message box.
trap {
    $msg = "vise-skate setup could not start:`r`n`r`n$($_ | Out-String)`r`n$($_.ScriptStackTrace)"
    try { Set-Content -LiteralPath (Join-Path $PSScriptRoot 'setup-gui-error.log') -Value $msg -Encoding utf8 } catch { }
    try { Add-Type -AssemblyName PresentationFramework; [void][System.Windows.MessageBox]::Show($msg, 'vise-skate setup', 'OK', 'Error') } catch { }
    exit 1
}

# WPF needs a single-threaded apartment: start again with -STA when this host is MTA.
if ([Threading.Thread]::CurrentThread.GetApartmentState() -ne 'STA') {
    $exe = (Get-Process -Id $PID).Path
    $argv = @('-NoProfile', '-STA', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath)
    foreach ($kv in $PSBoundParameters.GetEnumerator()) {
        if ($kv.Value -is [System.Management.Automation.SwitchParameter]) { if ($kv.Value) { $argv += "-$($kv.Key)" } }
        else { $argv += @("-$($kv.Key)", "$($kv.Value)") }
    }
    & $exe @argv
    exit $LASTEXITCODE
}
if ($Screenshot) { $Demo = $true; if (-not $ScreenshotDir) { $ScreenshotDir = Join-Path $Repo 'build\setup-screenshots' } }

Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase, System.Xaml
. (Join-Path $Repo 'tools\setup-checks.ps1')
$ChecksPath = Join-Path $Repo 'tools\setup-checks.ps1'
$ConfigPath = if ($Config) { $Config } else { Join-Path $Repo 'setup.config.ps1' }
$ExamplePath = Join-Path $Repo 'setup.config.example.ps1'
if ($Dev) { $Mode = 'Dev' }
if (-not $Mode) { $Mode = 'Player' }
$HavePrebuilt = (Get-VsMode $Repo) -eq 'Player'

# ---- the modern folder picker (IFileOpenDialog with FOS_PICKFOLDERS; WinForms' old tree dialog as the fallback) ---
$script:HavePicker = $false
try {
    if (-not ('VsSetup.FolderPicker' -as [type])) {
        Add-Type -Language CSharp -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
namespace VsSetup {
    [ComImport, Guid("DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7")] class FileOpenDialogCo { }
    [ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IShellItem {
        void BindToHandler(IntPtr pbc, ref Guid bhid, ref Guid riid, out IntPtr ppv);
        void GetParent(out IShellItem ppsi);
        void GetDisplayName(uint sigdn, [MarshalAs(UnmanagedType.LPWStr)] out string name);
        void GetAttributes(uint mask, out uint attribs);
        void Compare(IShellItem psi, uint hint, out int order);
    }
    [ComImport, Guid("d57c7288-d4ad-4768-be02-9d969532d960"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IFileOpenDialog {
        [PreserveSig] int Show(IntPtr parent);
        void SetFileTypes(uint c, IntPtr specs);
        void SetFileTypeIndex(uint i);
        void GetFileTypeIndex(out uint i);
        void Advise(IntPtr sink, out uint cookie);
        void Unadvise(uint cookie);
        void SetOptions(uint fos);
        void GetOptions(out uint fos);
        void SetDefaultFolder(IShellItem psi);
        void SetFolder(IShellItem psi);
        void GetFolder(out IShellItem psi);
        void GetCurrentSelection(out IShellItem psi);
        void SetFileName([MarshalAs(UnmanagedType.LPWStr)] string name);
        void GetFileName([MarshalAs(UnmanagedType.LPWStr)] out string name);
        void SetTitle([MarshalAs(UnmanagedType.LPWStr)] string title);
        void SetOkButtonLabel([MarshalAs(UnmanagedType.LPWStr)] string text);
        void SetFileNameLabel([MarshalAs(UnmanagedType.LPWStr)] string label);
        void GetResult(out IShellItem psi);
        void AddPlace(IShellItem psi, int fdap);
        void SetDefaultExtension([MarshalAs(UnmanagedType.LPWStr)] string ext);
        void Close(int hr);
        void SetClientGuid(ref Guid guid);
        void ClearClientData();
        void SetFilter(IntPtr filter);
        void GetResults(out IntPtr ppenum);
        void GetSelectedItems(out IntPtr ppsai);
    }
    public static class FolderPicker {
        [DllImport("shell32.dll", CharSet = CharSet.Unicode, PreserveSig = false)]
        static extern void SHCreateItemFromParsingName(string path, IntPtr pbc, ref Guid riid, out IShellItem item);
        // Returns the chosen folder, or null (cancelled).
        public static string Pick(IntPtr owner, string title, string start) {
            IFileOpenDialog d = (IFileOpenDialog)new FileOpenDialogCo();
            try {
                uint fos; d.GetOptions(out fos);
                d.SetOptions(fos | 0x20 | 0x40 | 0x800);   // PICKFOLDERS | FORCEFILESYSTEM | PATHMUSTEXIST
                if (!string.IsNullOrEmpty(title)) d.SetTitle(title);
                if (!string.IsNullOrEmpty(start) && System.IO.Directory.Exists(start)) {
                    Guid iid = new Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE");
                    IShellItem si;
                    try { SHCreateItemFromParsingName(start, IntPtr.Zero, ref iid, out si); d.SetFolder(si); } catch { }
                }
                if (d.Show(owner) != 0) return null;
                IShellItem res; d.GetResult(out res);
                string path; res.GetDisplayName(0x80058000, out path);   // SIGDN_FILESYSPATH
                return path;
            } finally { Marshal.ReleaseComObject(d); }
        }
    }
}
'@
    }
    $script:HavePicker = $true
} catch { $script:HavePicker = $false }

# ---- the window ---------------------------------------------------------------------------------------------------
[xml]$Xaml = @'
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
        xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        Title="vise-skate setup" Width="1040" Height="720" WindowStartupLocation="CenterScreen"
        WindowStyle="None" AllowsTransparency="True" Background="Transparent" ResizeMode="CanMinimize"
        FontFamily="Segoe UI" FontSize="13" Foreground="#E9ECF3" UseLayoutRounding="True"
        TextOptions.TextFormattingMode="Display">
  <Window.Resources>
    <SolidColorBrush x:Key="Bg" Color="#0E1016"/>
    <SolidColorBrush x:Key="CardBg" Color="#171B25"/>
    <SolidColorBrush x:Key="CardBorder" Color="#262C3A"/>
    <SolidColorBrush x:Key="Muted" Color="#8C93A8"/>
    <SolidColorBrush x:Key="Dim" Color="#5B6276"/>
    <SolidColorBrush x:Key="Accent" Color="#FF7A45"/>
    <LinearGradientBrush x:Key="AccentGrad" StartPoint="0,0" EndPoint="1,0">
      <GradientStop Color="#FF5E3A" Offset="0"/>
      <GradientStop Color="#FFA340" Offset="1"/>
    </LinearGradientBrush>
    <LinearGradientBrush x:Key="OkGrad" StartPoint="0,0" EndPoint="1,0">
      <GradientStop Color="#2BC48A" Offset="0"/>
      <GradientStop Color="#5BE3A8" Offset="1"/>
    </LinearGradientBrush>

    <Style x:Key="Btn" TargetType="Button">
      <Setter Property="Foreground" Value="#E9ECF3"/>
      <Setter Property="Background" Value="#232836"/>
      <Setter Property="BorderBrush" Value="#323A4D"/>
      <Setter Property="Padding" Value="18,9"/>
      <Setter Property="Cursor" Value="Hand"/>
      <Setter Property="FocusVisualStyle" Value="{x:Null}"/>
      <Setter Property="Template">
        <Setter.Value>
          <ControlTemplate TargetType="Button">
            <Grid>
              <Border x:Name="B" CornerRadius="8" Background="{TemplateBinding Background}" BorderBrush="{TemplateBinding BorderBrush}" BorderThickness="1"/>
              <Border x:Name="H" CornerRadius="8" Background="White" Opacity="0"/>
              <ContentPresenter Margin="{TemplateBinding Padding}" HorizontalAlignment="Center" VerticalAlignment="Center"/>
            </Grid>
            <ControlTemplate.Triggers>
              <Trigger Property="IsMouseOver" Value="True"><Setter TargetName="H" Property="Opacity" Value="0.07"/></Trigger>
              <Trigger Property="IsPressed" Value="True"><Setter TargetName="H" Property="Opacity" Value="0.14"/></Trigger>
              <Trigger Property="IsEnabled" Value="False"><Setter Property="Opacity" Value="0.38"/></Trigger>
            </ControlTemplate.Triggers>
          </ControlTemplate>
        </Setter.Value>
      </Setter>
    </Style>
    <Style x:Key="AccentBtn" TargetType="Button" BasedOn="{StaticResource Btn}">
      <Setter Property="Background" Value="{StaticResource AccentGrad}"/>
      <Setter Property="BorderBrush" Value="#FF8A55"/>
      <Setter Property="Foreground" Value="#1B0E08"/>
      <Setter Property="FontWeight" Value="SemiBold"/>
    </Style>
    <Style x:Key="MiniBtn" TargetType="Button" BasedOn="{StaticResource Btn}">
      <Setter Property="Padding" Value="11,5"/>
      <Setter Property="FontSize" Value="12"/>
      <Setter Property="Margin" Value="6,0,0,0"/>
    </Style>
    <Style x:Key="ChromeBtn" TargetType="Button">
      <Setter Property="Foreground" Value="#B8BED0"/>
      <Setter Property="Width" Value="44"/>
      <Setter Property="Height" Value="32"/>
      <Setter Property="Cursor" Value="Hand"/>
      <Setter Property="FocusVisualStyle" Value="{x:Null}"/>
      <Setter Property="Template">
        <Setter.Value>
          <ControlTemplate TargetType="Button">
            <Border x:Name="B" Background="Transparent" CornerRadius="6">
              <ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center"/>
            </Border>
            <ControlTemplate.Triggers>
              <Trigger Property="IsMouseOver" Value="True"><Setter TargetName="B" Property="Background" Value="#2A2F3D"/></Trigger>
            </ControlTemplate.Triggers>
          </ControlTemplate>
        </Setter.Value>
      </Setter>
    </Style>
    <Style x:Key="PathBox" TargetType="TextBox">
      <Setter Property="Background" Value="#10131B"/>
      <Setter Property="Foreground" Value="#E9ECF3"/>
      <Setter Property="CaretBrush" Value="#FFA340"/>
      <Setter Property="SelectionBrush" Value="#FF7A45"/>
      <Setter Property="BorderBrush" Value="#2A3142"/>
      <Setter Property="FontFamily" Value="Cascadia Mono, Consolas"/>
      <Setter Property="FontSize" Value="12.5"/>
      <Setter Property="Padding" Value="8,6"/>
      <Setter Property="VerticalContentAlignment" Value="Center"/>
      <Setter Property="Template">
        <Setter.Value>
          <ControlTemplate TargetType="TextBox">
            <Border x:Name="B" CornerRadius="7" Background="{TemplateBinding Background}" BorderBrush="{TemplateBinding BorderBrush}" BorderThickness="1">
              <ScrollViewer x:Name="PART_ContentHost" Margin="{TemplateBinding Padding}" VerticalAlignment="Center"/>
            </Border>
            <ControlTemplate.Triggers>
              <Trigger Property="IsKeyboardFocused" Value="True"><Setter TargetName="B" Property="BorderBrush" Value="#FF7A45"/></Trigger>
              <Trigger Property="IsMouseOver" Value="True"><Setter TargetName="B" Property="Background" Value="#131722"/></Trigger>
            </ControlTemplate.Triggers>
          </ControlTemplate>
        </Setter.Value>
      </Setter>
    </Style>
    <Style x:Key="Switch" TargetType="CheckBox">
      <Setter Property="Foreground" Value="#E9ECF3"/>
      <Setter Property="Cursor" Value="Hand"/>
      <Setter Property="FocusVisualStyle" Value="{x:Null}"/>
      <Setter Property="Template">
        <Setter.Value>
          <ControlTemplate TargetType="CheckBox">
            <Grid Background="Transparent">
              <Grid.ColumnDefinitions><ColumnDefinition Width="Auto"/><ColumnDefinition Width="*"/></Grid.ColumnDefinitions>
              <Border x:Name="Track" Width="42" Height="24" CornerRadius="12" Background="#2A3042" BorderBrush="#3A4256" BorderThickness="1" VerticalAlignment="Top" Margin="0,2,0,0">
                <Ellipse x:Name="Knob" Width="16" Height="16" Fill="#9AA1B4" HorizontalAlignment="Left" Margin="3,0,0,0">
                  <Ellipse.RenderTransform><TranslateTransform x:Name="KnobX" X="0"/></Ellipse.RenderTransform>
                </Ellipse>
              </Border>
              <ContentPresenter Grid.Column="1" Margin="14,0,0,0" VerticalAlignment="Top"/>
            </Grid>
            <ControlTemplate.Triggers>
              <Trigger Property="IsChecked" Value="True">
                <Setter TargetName="Track" Property="Background" Value="{StaticResource AccentGrad}"/>
                <Setter TargetName="Track" Property="BorderBrush" Value="#FF8A55"/>
                <Setter TargetName="Knob" Property="Fill" Value="White"/>
                <Setter TargetName="Knob" Property="Margin" Value="21,0,0,0"/>
              </Trigger>
              <Trigger Property="IsEnabled" Value="False"><Setter Property="Opacity" Value="0.4"/></Trigger>
            </ControlTemplate.Triggers>
          </ControlTemplate>
        </Setter.Value>
      </Setter>
    </Style>
    <Style x:Key="Bar" TargetType="ProgressBar">
      <Setter Property="Foreground" Value="{StaticResource AccentGrad}"/>
      <Setter Property="Height" Value="10"/>
      <Setter Property="Minimum" Value="0"/>
      <Setter Property="Maximum" Value="100"/>
      <Setter Property="Template">
        <Setter.Value>
          <ControlTemplate TargetType="ProgressBar">
            <Grid x:Name="TemplateRoot" ClipToBounds="True">
              <VisualStateManager.VisualStateGroups>
                <VisualStateGroup x:Name="CommonStates">
                  <VisualState x:Name="Determinate"/>
                  <VisualState x:Name="Indeterminate">
                    <Storyboard RepeatBehavior="Forever">
                      <DoubleAnimation Storyboard.TargetName="Glow" Storyboard.TargetProperty="(UIElement.RenderTransform).(TranslateTransform.X)" From="-160" To="900" Duration="0:0:1.6"/>
                    </Storyboard>
                  </VisualState>
                </VisualStateGroup>
              </VisualStateManager.VisualStateGroups>
              <Border x:Name="PART_Track" CornerRadius="5" Background="#232838"/>
              <Border x:Name="PART_Indicator" CornerRadius="5" HorizontalAlignment="Left" Background="{TemplateBinding Foreground}"/>
              <Border x:Name="Glow" Width="160" CornerRadius="5" HorizontalAlignment="Left" Opacity="0">
                <Border.Background>
                  <LinearGradientBrush StartPoint="0,0" EndPoint="1,0">
                    <GradientStop Color="#00FF7A45" Offset="0"/>
                    <GradientStop Color="#FFFF8A50" Offset="0.5"/>
                    <GradientStop Color="#00FFA340" Offset="1"/>
                  </LinearGradientBrush>
                </Border.Background>
                <Border.RenderTransform><TranslateTransform X="-160"/></Border.RenderTransform>
              </Border>
            </Grid>
            <ControlTemplate.Triggers>
              <Trigger Property="IsIndeterminate" Value="True">
                <Setter TargetName="Glow" Property="Opacity" Value="1"/>
                <Setter TargetName="PART_Indicator" Property="Visibility" Value="Collapsed"/>
              </Trigger>
            </ControlTemplate.Triggers>
          </ControlTemplate>
        </Setter.Value>
      </Setter>
    </Style>
    <Style TargetType="ScrollBar">
      <Setter Property="Width" Value="10"/>
      <Setter Property="MinWidth" Value="10"/>
      <Setter Property="Template">
        <Setter.Value>
          <ControlTemplate TargetType="ScrollBar">
            <Track x:Name="PART_Track" IsDirectionReversed="True">
              <Track.Thumb>
                <Thumb>
                  <Thumb.Template>
                    <ControlTemplate TargetType="Thumb"><Border CornerRadius="4" Background="#353C50" Margin="2"/></ControlTemplate>
                  </Thumb.Template>
                </Thumb>
              </Track.Thumb>
            </Track>
          </ControlTemplate>
        </Setter.Value>
      </Setter>
    </Style>
    <Style x:Key="Card" TargetType="Border">
      <Setter Property="Background" Value="#171B25"/>
      <Setter Property="BorderBrush" Value="#262C3A"/>
      <Setter Property="BorderThickness" Value="1"/>
      <Setter Property="CornerRadius" Value="12"/>
      <Setter Property="Padding" Value="20,16"/>
    </Style>
    <Style x:Key="H1" TargetType="TextBlock">
      <Setter Property="FontFamily" Value="Segoe UI Variable Display, Segoe UI"/>
      <Setter Property="FontSize" Value="22"/>
      <Setter Property="FontWeight" Value="SemiBold"/>
      <Setter Property="Margin" Value="0,0,0,4"/>
    </Style>
    <Style x:Key="H2" TargetType="TextBlock">
      <Setter Property="FontSize" Value="14.5"/>
      <Setter Property="FontWeight" Value="SemiBold"/>
      <Setter Property="Margin" Value="0,0,0,8"/>
    </Style>
    <Style x:Key="Body" TargetType="TextBlock">
      <Setter Property="Foreground" Value="#B4BACB"/>
      <Setter Property="TextWrapping" Value="Wrap"/>
      <Setter Property="LineHeight" Value="20"/>
    </Style>
  </Window.Resources>

  <Border x:Name="RootBorder" CornerRadius="14" Background="{StaticResource Bg}" BorderBrush="#2A3040" BorderThickness="1" ClipToBounds="True">
    <Grid>
      <Grid.RowDefinitions>
        <RowDefinition Height="112"/>
        <RowDefinition Height="52"/>
        <RowDefinition Height="*"/>
        <RowDefinition Height="68"/>
      </Grid.RowDefinitions>

      <!-- header: a skateboard drawn with shapes, the title, the window buttons -->
      <Border x:Name="TitleBar" Grid.Row="0" CornerRadius="13,13,0,0">
        <Border.Background>
          <LinearGradientBrush StartPoint="0,0" EndPoint="1,1">
            <GradientStop Color="#241520" Offset="0"/>
            <GradientStop Color="#161A27" Offset="0.55"/>
            <GradientStop Color="#111521" Offset="1"/>
          </LinearGradientBrush>
        </Border.Background>
        <Grid>
          <Ellipse Width="320" Height="320" HorizontalAlignment="Left" Margin="-90,-150,0,0" Opacity="0.22">
            <Ellipse.Fill>
              <RadialGradientBrush>
                <GradientStop Color="#FF6A3D" Offset="0"/>
                <GradientStop Color="#00FF6A3D" Offset="1"/>
              </RadialGradientBrush>
            </Ellipse.Fill>
          </Ellipse>
          <Canvas Width="170" Height="90" HorizontalAlignment="Left" Margin="26,12,0,0">
            <Line X1="4" Y1="40" X2="30" Y2="40" Stroke="#5B6276" StrokeThickness="2.5" StrokeStartLineCap="Round" StrokeEndLineCap="Round" Opacity="0.7"/>
            <Line X1="0" Y1="50" X2="22" Y2="50" Stroke="#5B6276" StrokeThickness="2.5" StrokeStartLineCap="Round" StrokeEndLineCap="Round" Opacity="0.45"/>
            <Line X1="10" Y1="60" X2="28" Y2="60" Stroke="#5B6276" StrokeThickness="2.5" StrokeStartLineCap="Round" StrokeEndLineCap="Round" Opacity="0.3"/>
            <Canvas Canvas.Left="34" Canvas.Top="14">
              <Canvas.RenderTransform><RotateTransform Angle="-11" CenterX="64" CenterY="34"/></Canvas.RenderTransform>
              <Path Data="M 18,48 L 30,48 L 27,55 L 21,55 Z" Fill="#9AA3B8"/>
              <Path Data="M 98,48 L 110,48 L 107,55 L 101,55 Z" Fill="#9AA3B8"/>
              <Ellipse Canvas.Left="17" Canvas.Top="52" Width="14" Height="14" Fill="#ECEFF5" Stroke="#6B7389" StrokeThickness="2"/>
              <Ellipse Canvas.Left="97" Canvas.Top="52" Width="14" Height="14" Fill="#ECEFF5" Stroke="#6B7389" StrokeThickness="2"/>
              <Path Data="M 4,38 Q 0,38 1,33 L 3,28 Q 6,34 14,41 L 114,41 Q 122,34 125,28 L 127,33 Q 128,38 124,38 L 120,45 Q 118,48 112,48 L 16,48 Q 10,48 8,45 Z" Stroke="#FFB07A" StrokeThickness="1">
                <Path.Fill>
                  <LinearGradientBrush StartPoint="0,0" EndPoint="1,0">
                    <GradientStop Color="#FF5E3A" Offset="0"/>
                    <GradientStop Color="#FFA340" Offset="1"/>
                  </LinearGradientBrush>
                </Path.Fill>
              </Path>
              <Path Data="M 30,44 L 98,44" Stroke="#1B0E08" StrokeThickness="1.2" Opacity="0.35" StrokeDashArray="2 3"/>
            </Canvas>
            <Ellipse Canvas.Left="150" Canvas.Top="10" Width="5" Height="5" Fill="#FFA340"/>
            <Ellipse Canvas.Left="160" Canvas.Top="22" Width="3" Height="3" Fill="#FF7A45" Opacity="0.7"/>
            <Ellipse Canvas.Left="143" Canvas.Top="2" Width="3" Height="3" Fill="#FFC27A" Opacity="0.6"/>
          </Canvas>
          <StackPanel Margin="210,24,0,0" VerticalAlignment="Top">
            <StackPanel Orientation="Horizontal">
              <TextBlock Text="vise-skate" FontFamily="Segoe UI Variable Display, Segoe UI" FontSize="32" FontWeight="Bold" Foreground="White"/>
              <Border Background="{StaticResource AccentGrad}" CornerRadius="6" Padding="9,2" Margin="12,6,0,0" VerticalAlignment="Center">
                <TextBlock Text="SETUP" FontSize="12" FontWeight="Bold" Foreground="#1B0E08"/>
              </Border>
              <Border x:Name="DemoBadge" Background="#2A3042" CornerRadius="6" Padding="9,2" Margin="8,6,0,0" VerticalAlignment="Center" Visibility="Collapsed">
                <TextBlock Text="DEMO" FontSize="12" FontWeight="Bold" Foreground="#FFC24B"/>
              </Border>
            </StackPanel>
            <TextBlock Text="Skate 3 riding in GTA VI &#x00B7; a VISE plugin &#x00B7; everything is built from your own game files" Foreground="#9AA1B4" Margin="2,2,0,0"/>
          </StackPanel>
          <StackPanel Orientation="Horizontal" HorizontalAlignment="Right" VerticalAlignment="Top" Margin="0,8,10,0">
            <Button x:Name="BtnMin" Style="{StaticResource ChromeBtn}" ToolTip="Minimize">
              <Path Data="M 0,0 L 10,0" Stroke="#B8BED0" StrokeThickness="1.4"/>
            </Button>
            <Button x:Name="BtnClose" Style="{StaticResource ChromeBtn}" ToolTip="Close">
              <Path Data="M 0,0 L 10,10 M 10,0 L 0,10" Stroke="#B8BED0" StrokeThickness="1.4"/>
            </Button>
          </StackPanel>
        </Grid>
      </Border>

      <!-- stepper -->
      <Border Grid.Row="1" BorderBrush="#1F2431" BorderThickness="0,1,0,1" Background="#11141C">
        <StackPanel x:Name="Stepper" Orientation="Horizontal" Margin="30,0,0,0" VerticalAlignment="Center"/>
      </Border>

      <!-- pages -->
      <Grid Grid.Row="2" Margin="30,18,30,8">
        <!-- Welcome -->
        <Grid x:Name="PageWelcome">
        <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
        <Border x:Name="WelcomeBanner" Background="#2A2214" BorderBrush="#5A4520" BorderThickness="1" CornerRadius="10" Padding="16,10" Margin="0,0,0,12" Visibility="Collapsed">
          <TextBlock x:Name="WelcomeBannerText" Foreground="#FFC24B" TextWrapping="Wrap"/>
        </Border>
        <!-- player welcome -->
        <Grid x:Name="WelcomePlayer" Grid.Row="1">
          <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/></Grid.RowDefinitions>
          <StackPanel>
            <TextBlock Style="{StaticResource H1}" FontSize="26" Text="Skate 3 in GTA VI, in three clicks"/>
            <TextBlock Style="{StaticResource Body}" Margin="0,0,0,16" Text="Point the wizard at your games, press Install, grab a coffee. It converts what it needs from YOUR copies of GTA VI and Skate 3 on this PC, then installs the mod into larp. Nothing from the games is downloaded or shared."/>
          </StackPanel>
          <Grid Grid.Row="1">
            <Grid.ColumnDefinitions><ColumnDefinition/><ColumnDefinition Width="16"/><ColumnDefinition/><ColumnDefinition Width="16"/><ColumnDefinition/></Grid.ColumnDefinitions>
            <Border Style="{StaticResource Card}">
              <StackPanel>
                <TextBlock Style="{StaticResource H2}" Text="You need"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; GTA VI (Xbox Series 1.0.2.1 dump) running on larp"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; VISE installed in larp"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; Skate 3 for Xbox 360 as an ISO (e.g. Skate3.iso, a dump of your own disc) or its extracted folder"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; A controller"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; About 5 GB free disk space"/>
              </StackPanel>
            </Border>
            <Border Grid.Column="2" Style="{StaticResource Card}">
              <StackPanel>
                <TextBlock Style="{StaticResource H2}" Text="What happens"/>
                <TextBlock Style="{StaticResource Body}" Text="1. Your folders are found automatically where possible."/>
                <TextBlock Style="{StaticResource Body}" Text="2. Skate 3's physics, skater, HUD and sounds are converted."/>
                <TextBlock Style="{StaticResource Body}" Text="3. The skateboard, ramps, card previews and the city's collision and grind rails are built from GTA VI."/>
                <TextBlock Style="{StaticResource Body}" Text="4. Everything is installed into larp (the game is closed first if it runs; you are asked)."/>
              </StackPanel>
            </Border>
            <Border Grid.Column="4" Style="{StaticResource Card}">
              <StackPanel>
                <TextBlock Style="{StaticResource H2}" Text="How long"/>
                <TextBlock Style="{StaticResource Body}" Text="About 15-25 minutes the first time, mostly the city's collision (you can switch that off under Advanced: about 5-10 minutes then)."/>
                <TextBlock Style="{StaticResource Body}" Margin="0,10,0,0" Text="No Visual Studio, CMake or Rust needed. Python is only used to convert Skate 3: if no suitable one is found, the Downloads page offers an official portable one (~31 MB, kept in this folder)."/>
              </StackPanel>
            </Border>
          </Grid>
        </Grid>
        <!-- developer welcome -->
        <Grid x:Name="WelcomeDev" Grid.Row="1" Visibility="Collapsed">
          <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/></Grid.RowDefinitions>
          <StackPanel>
            <TextBlock Style="{StaticResource H1}" Text="Developer setup: build everything from source"/>
            <TextBlock Style="{StaticResource Body}" Margin="0,0,0,16" Text="This wizard checks your tools, rebuilds the game-derived files from YOUR copies of GTA VI and Skate 3, builds the plugin and can install it into larp. Nothing from the games is downloaded or shared: it all stays on this PC, in the repository's ignored generated\ folder and your Skate data folder."/>
          </StackPanel>
          <Grid Grid.Row="1">
            <Grid.ColumnDefinitions><ColumnDefinition/><ColumnDefinition Width="16"/><ColumnDefinition/><ColumnDefinition Width="16"/><ColumnDefinition/></Grid.ColumnDefinitions>
            <Border Style="{StaticResource Card}" VerticalAlignment="Stretch">
              <StackPanel>
                <TextBlock Style="{StaticResource H2}" Text="What it does"/>
                <TextBlock Style="{StaticResource Body}" Text="1. Checks every dependency (the same checks as setup.ps1 -CheckOnly)."/>
                <TextBlock Style="{StaticResource Body}" Text="2. Builds the Skate runtime (Rust) and the rail census tool."/>
                <TextBlock Style="{StaticResource Body}" Text="3. Optional: converts your Skate 3 disc (physics, skater, HUD, sounds)."/>
                <TextBlock Style="{StaticResource Body}" Text="4. Generates the board model, ramps, previews and park rails from your GTA VI dump."/>
                <TextBlock Style="{StaticResource Body}" Text="5. Optional: the whole-map world data (collision, rails)."/>
                <TextBlock Style="{StaticResource Body}" Text="6. Builds vise-skate.asi and, if you want, installs it."/>
              </StackPanel>
            </Border>
            <Border Grid.Column="2" Style="{StaticResource Card}">
              <StackPanel>
                <TextBlock Style="{StaticResource H2}" Text="What you need"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; Your GTA VI Xbox Series 1.0.2.1 dump (exe + .rpf)"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; Skate 3 for Xbox 360 as an ISO (Skate3.iso, a dump of your own disc) or its extracted folder"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; larp with VISE installed, and a VISE checkout"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; vicerpf.exe, Python 3.12+, CMake 3.24+ with VS 2026 Build Tools, Rust (rustup)"/>
                <TextBlock Style="{StaticResource Body}" Text="&#x2022; For Skate 3 data: a Python with numpy + Pillow (the pinned donor tools and SK8V source: the Downloads page)"/>
                <TextBlock x:Name="WelcomeConfig" Style="{StaticResource Body}" Margin="0,12,0,0" Foreground="#FFA340"/>
              </StackPanel>
            </Border>
            <Border Grid.Column="4" Style="{StaticResource Card}">
              <StackPanel>
                <TextBlock Style="{StaticResource H2}" Text="Time and disk (first run)"/>
                <Grid x:Name="WelcomeTable"/>
                <TextBlock Style="{StaticResource Body}" Margin="0,12,0,0" Foreground="#8C93A8" FontSize="12" Text="Later runs only redo what changed or is missing. The wizard remembers how long each step took and uses that for its estimates."/>
              </StackPanel>
            </Border>
          </Grid>
        </Grid>
        <DockPanel Grid.Row="2" Margin="0,12,0,0">
          <Button x:Name="BtnModeSwitch" DockPanel.Dock="Right" Style="{StaticResource MiniBtn}" Content="Developer setup"/>
          <TextBlock x:Name="WelcomeModeNote" Foreground="#5B6276" FontSize="12" VerticalAlignment="Center" TextWrapping="Wrap"/>
        </DockPanel>
        </Grid>

        <!-- Paths -->
        <Grid x:Name="PagePaths" Visibility="Collapsed">
          <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/></Grid.RowDefinitions>
          <DockPanel Margin="0,0,0,10">
            <StackPanel Orientation="Horizontal" DockPanel.Dock="Right" VerticalAlignment="Bottom">
              <Button x:Name="BtnAutoAll" Style="{StaticResource MiniBtn}" Content="Auto-detect empty"/>
              <Button x:Name="BtnRecheck" Style="{StaticResource MiniBtn}" Content="Check again"/>
            </StackPanel>
            <StackPanel>
              <TextBlock x:Name="PathsTitle" Style="{StaticResource H1}" Text="Where things are"/>
              <TextBlock x:Name="PathsSub" Style="{StaticResource Body}" Text="Pick each folder or file. Every row is checked as you type, with the same checks setup.ps1 runs."/>
            </StackPanel>
          </DockPanel>
          <ScrollViewer Grid.Row="1" VerticalScrollBarVisibility="Auto" HorizontalScrollBarVisibility="Disabled" Padding="0,0,6,0">
            <StackPanel>
              <StackPanel x:Name="PathRows"/>
              <TextBlock x:Name="PlayerNote" Foreground="#8C93A8" FontSize="12" Margin="4,2,0,8" TextWrapping="Wrap" Visibility="Collapsed"/>
              <Button x:Name="BtnAdvanced" Style="{StaticResource MiniBtn}" Margin="0,4,0,8" HorizontalAlignment="Left" Content="Advanced &#x25BE;" Visibility="Collapsed"/>
              <StackPanel x:Name="AdvPanel" Visibility="Collapsed">
                <Border Style="{StaticResource Card}" Margin="0,0,0,8" Padding="18,12">
                  <StackPanel>
                    <CheckBox x:Name="PlSkate" Style="{StaticResource Switch}" Margin="0,0,0,10">
                      <StackPanel>
                        <TextBlock Text="Convert Skate 3 data" FontWeight="SemiBold"/>
                        <TextBlock Style="{StaticResource Body}" Text="Physics, skater, HUD and sounds from your Skate 3 ISO (about 5 min, ~2 GB; quick when already done). Off = layer mode."/>
                      </StackPanel>
                    </CheckBox>
                    <CheckBox x:Name="PlWorld" Style="{StaticResource Switch}" Margin="0,0,0,10">
                      <StackPanel>
                        <TextBlock Text="World data: the city's exact collision and grind rails (recommended)" FontWeight="SemiBold"/>
                        <TextBlock x:Name="PlWorldSub" Style="{StaticResource Body}" Text="30-60 min and ~2 GB the first time. Off = the plugin samples the ground live (less accurate)."/>
                      </StackPanel>
                    </CheckBox>
                    <CheckBox x:Name="PlForce" Style="{StaticResource Switch}" Margin="0,0,0,10">
                      <StackPanel>
                        <TextBlock Text="Regenerate everything" FontWeight="SemiBold"/>
                        <TextBlock Style="{StaticResource Body}" Text="Rebuild files that already exist (normally kept)."/>
                      </StackPanel>
                    </CheckBox>
                    <CheckBox x:Name="PlGoofy" Style="{StaticResource Switch}" Margin="0,0,0,10">
                      <StackPanel>
                        <TextBlock Text="Goofy stance" FontWeight="SemiBold"/>
                        <TextBlock Style="{StaticResource Body}" Text="Right foot forward (off = regular). Written into the installed vise-skate.ini."/>
                      </StackPanel>
                    </CheckBox>
                    <CheckBox x:Name="PlRestart" Style="{StaticResource Switch}">
                      <StackPanel>
                        <TextBlock Text="Close and restart the game without asking" FontWeight="SemiBold"/>
                        <TextBlock Style="{StaticResource Body}" Text="Off = if the game is running, a dialog asks first."/>
                      </StackPanel>
                    </CheckBox>
                  </StackPanel>
                </Border>
                <StackPanel x:Name="AdvRows"/>
              </StackPanel>
            </StackPanel>
          </ScrollViewer>
        </Grid>

        <!-- Options -->
        <Grid x:Name="PageOptions" Visibility="Collapsed">
          <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
          <StackPanel>
            <TextBlock Style="{StaticResource H1}" Text="What should run"/>
            <TextBlock Style="{StaticResource Body}" Margin="0,0,0,12" Text="Existing outputs are kept unless you force a rebuild, so a second run is quick."/>
          </StackPanel>
          <ScrollViewer Grid.Row="1" VerticalScrollBarVisibility="Auto" HorizontalScrollBarVisibility="Disabled" Padding="0,0,6,0">
            <StackPanel>
              <Border Style="{StaticResource Card}" Margin="0,0,0,10" Padding="20,14">
                <DockPanel>
                  <TextBlock x:Name="OptSkateDataCost" DockPanel.Dock="Right" Foreground="#8C93A8" FontSize="12" VerticalAlignment="Top" Text="10-20 min &#x00B7; ~2 GB"/>
                  <CheckBox x:Name="OptSkateData" Style="{StaticResource Switch}">
                    <StackPanel>
                      <TextBlock Text="Skate 3 data" FontWeight="SemiBold" FontSize="14"/>
                      <TextBlock x:Name="OptSkateDataSub" Style="{StaticResource Body}" Text="Convert your Skate 3 disc into the Skate data folder: physics, skater, trick HUD and sounds. Without it the plugin runs in layer mode."/>
                    </StackPanel>
                  </CheckBox>
                </DockPanel>
              </Border>
              <Border Style="{StaticResource Card}" Margin="0,0,0,10" Padding="20,14">
                <DockPanel>
                  <TextBlock DockPanel.Dock="Right" Foreground="#8C93A8" FontSize="12" VerticalAlignment="Top" Text="5-10 min &#x00B7; ~1 GB"/>
                  <StackPanel>
                    <CheckBox x:Name="OptGenerate" Style="{StaticResource Switch}">
                      <StackPanel>
                        <TextBlock Text="Generators" FontWeight="SemiBold" FontSize="14"/>
                        <TextBlock Style="{StaticResource Body}" Text="Board model, board catalogue, ramps, card previews and skate park rails from your GTA VI dump (and the rail census tool they use)."/>
                      </StackPanel>
                    </CheckBox>
                    <CheckBox x:Name="OptForce" Style="{StaticResource Switch}" Margin="56,10,0,0">
                      <TextBlock Style="{StaticResource Body}" Text="Force: regenerate everything, even files that exist (-Force)"/>
                    </CheckBox>
                  </StackPanel>
                </DockPanel>
              </Border>
              <Border Style="{StaticResource Card}" Margin="0,0,0,10" Padding="20,14">
                <DockPanel>
                  <TextBlock DockPanel.Dock="Right" Foreground="#FFC24B" FontSize="12" VerticalAlignment="Top" Text="30-60 min &#x00B7; ~2 GB"/>
                  <CheckBox x:Name="OptWorldData" Style="{StaticResource Switch}">
                    <StackPanel>
                      <TextBlock Text="World data (recommended, long)" FontWeight="SemiBold" FontSize="14"/>
                      <TextBlock Style="{StaticResource Body}" Text="The whole map's exact collision tiles, map-wide grind rails and vehicle / prop collision. About 5-10 minutes, about 2 GB, uses most CPU cores. Without it the plugin samples the world live."/>
                    </StackPanel>
                  </CheckBox>
                </DockPanel>
              </Border>
              <Border Style="{StaticResource Card}" Margin="0,0,0,10" Padding="20,14">
                <DockPanel>
                  <TextBlock DockPanel.Dock="Right" Foreground="#8C93A8" FontSize="12" VerticalAlignment="Top" Text="5-10 min first time"/>
                  <CheckBox x:Name="OptBuild" Style="{StaticResource Switch}">
                    <StackPanel>
                      <TextBlock Text="Build" FontWeight="SemiBold" FontSize="14"/>
                      <TextBlock Style="{StaticResource Body}" Text="The Skate runtime (cargo, SkateVRuntime.dll) and the plugin (CMake + MSVC, vise-skate.asi)."/>
                    </StackPanel>
                  </CheckBox>
                </DockPanel>
              </Border>
              <Border Style="{StaticResource Card}" Margin="0,0,0,4" Padding="20,14">
                <DockPanel>
                  <TextBlock DockPanel.Dock="Right" Foreground="#8C93A8" FontSize="12" VerticalAlignment="Top" Text="seconds"/>
                  <StackPanel>
                    <CheckBox x:Name="OptInstall" Style="{StaticResource Switch}">
                      <StackPanel>
                        <TextBlock Text="Install into larp" FontWeight="SemiBold" FontSize="14"/>
                        <TextBlock Style="{StaticResource Body}" Text="Copy the plugin, runtime, ini and data into larp's bin folder (replaced files are backed up). If the game is running, a dialog asks first."/>
                      </StackPanel>
                    </CheckBox>
                    <CheckBox x:Name="OptRestart" Style="{StaticResource Switch}" Margin="56,10,0,0">
                      <TextBlock Style="{StaticResource Body}" Text="Close the game without asking and start it again afterwards (-ForceClose -Restart)"/>
                    </CheckBox>
                  </StackPanel>
                </DockPanel>
              </Border>
            </StackPanel>
          </ScrollViewer>
          <Border Grid.Row="2" Style="{StaticResource Card}" Margin="0,10,0,0" Padding="18,10">
            <StackPanel>
              <TextBlock x:Name="OptSummary" FontWeight="SemiBold"/>
              <TextBlock x:Name="OptProblems" Style="{StaticResource Body}" Foreground="#FF7D89" Margin="0,2,0,0"/>
            </StackPanel>
          </Border>
        </Grid>

        <!-- Downloads: every external file this run needs (downloads.json), one card each; nothing is fetched unasked -->
        <Grid x:Name="PageDownloads" Visibility="Collapsed">
          <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/></Grid.RowDefinitions>
          <StackPanel>
            <TextBlock Style="{StaticResource H1}" Text="Downloads"/>
            <TextBlock Style="{StaticResource Body}" Margin="0,0,0,12" Text="Everything setup needs from the internet for your choices, pinned to an exact version. Let the wizard download it, or download it yourself in your browser (Open link) and pick the file with I have it. Files go to downloads\ in this folder and are checked (SHA-256, or the commit id of a GitHub source zip) before use; setup itself never downloads."/>
            <TextBlock x:Name="DlNone" Style="{StaticResource Body}" Foreground="#5BE3A8" Margin="0,0,0,10" Text="Nothing to download for these options."/>
          </StackPanel>
          <ScrollViewer Grid.Row="1" VerticalScrollBarVisibility="Auto" HorizontalScrollBarVisibility="Disabled" Padding="0,0,6,0">
            <StackPanel x:Name="DlCards"/>
          </ScrollViewer>
        </Grid>

        <!-- Run -->
        <Grid x:Name="PageRun" Visibility="Collapsed">
          <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
          <Border Style="{StaticResource Card}" Padding="20,14">
            <Grid>
              <Grid.ColumnDefinitions><ColumnDefinition Width="*"/><ColumnDefinition Width="Auto"/></Grid.ColumnDefinitions>
              <StackPanel>
                <TextBlock x:Name="RunTitle" Style="{StaticResource H2}" FontSize="16" Margin="0,0,0,2" Text="Setting up"/>
                <TextBlock x:Name="RunOverallInfo" Foreground="#8C93A8" FontSize="12"/>
                <ProgressBar x:Name="RunOverallBar" Style="{StaticResource Bar}" Height="12" Margin="0,10,0,14"/>
                <DockPanel>
                  <TextBlock x:Name="RunStepTime" DockPanel.Dock="Right" Foreground="#8C93A8" FontSize="12"/>
                  <TextBlock x:Name="RunStepTitle" FontWeight="SemiBold"/>
                </DockPanel>
                <ProgressBar x:Name="RunStepBar" Style="{StaticResource Bar}" Height="6" Margin="0,7,0,6"/>
                <TextBlock x:Name="RunStepInfo" Foreground="#8C93A8" FontSize="12" FontFamily="Cascadia Mono, Consolas" TextTrimming="CharacterEllipsis"/>
              </StackPanel>
              <TextBlock x:Name="RunOverallPct" Grid.Column="1" FontFamily="Segoe UI Variable Display, Segoe UI" FontSize="40" FontWeight="Bold" Margin="24,0,0,0" VerticalAlignment="Top" Foreground="White" Text="0%"/>
            </Grid>
          </Border>
          <Border Grid.Row="1" Style="{StaticResource Card}" Margin="0,10,0,0" Padding="8,8">
            <ScrollViewer x:Name="StepScroll" VerticalScrollBarVisibility="Auto" HorizontalScrollBarVisibility="Disabled">
              <StackPanel x:Name="StepList"/>
            </ScrollViewer>
          </Border>
          <Grid Grid.Row="2" Margin="0,8,0,0">
            <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
            <DockPanel>
              <TextBlock x:Name="LogPath" DockPanel.Dock="Right" Foreground="#5B6276" FontSize="11.5" VerticalAlignment="Center" TextTrimming="CharacterEllipsis" MaxWidth="620"/>
              <Button x:Name="BtnLogToggle" Style="{StaticResource MiniBtn}" Margin="0" HorizontalAlignment="Left" Content="Show live log"/>
            </DockPanel>
            <Border x:Name="LogPane" Grid.Row="1" Height="190" Margin="0,8,0,0" CornerRadius="10" Background="#0A0C11" BorderBrush="#232938" BorderThickness="1" Visibility="Collapsed">
              <TextBox x:Name="LogBox" IsReadOnly="True" Background="Transparent" BorderThickness="0" Foreground="#AEB5C7" FontFamily="Cascadia Mono, Consolas"
                       FontSize="11.5" TextWrapping="Wrap" VerticalScrollBarVisibility="Auto" Padding="10,8" CaretBrush="Transparent"/>
            </Border>
          </Grid>
        </Grid>

        <!-- Done -->
        <Grid x:Name="PageDone" Visibility="Collapsed">
          <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
          <StackPanel Orientation="Horizontal" Margin="0,0,0,14">
            <Viewbox Width="54" Height="54"><Grid x:Name="DoneIcon" Width="20" Height="20"/></Viewbox>
            <StackPanel Margin="16,0,0,0" VerticalAlignment="Center">
              <TextBlock x:Name="DoneTitle" Style="{StaticResource H1}" Text="All set"/>
              <TextBlock x:Name="DoneSub" Style="{StaticResource Body}"/>
            </StackPanel>
          </StackPanel>
          <Border Grid.Row="1" Style="{StaticResource Card}" Padding="8,8">
            <ScrollViewer VerticalScrollBarVisibility="Auto" HorizontalScrollBarVisibility="Disabled">
              <StackPanel x:Name="DoneTable"/>
            </ScrollViewer>
          </Border>
          <WrapPanel Grid.Row="2" Margin="0,12,0,0">
            <Button x:Name="BtnOpenLog" Style="{StaticResource MiniBtn}" Margin="0,0,8,0" Content="Open the log"/>
            <Button x:Name="BtnOpenGenerated" Style="{StaticResource MiniBtn}" Margin="0,0,8,0" Content="Open generated\"/>
            <Button x:Name="BtnOpenBuild" Style="{StaticResource MiniBtn}" Margin="0,0,8,0" Content="Open build\Release"/>
            <Button x:Name="BtnOpenSkateData" Style="{StaticResource MiniBtn}" Margin="0,0,8,0" Content="Open the Skate data folder"/>
            <Button x:Name="BtnOpenBin" Style="{StaticResource MiniBtn}" Margin="0,0,8,0" Content="Open larp's bin"/>
            <Button x:Name="BtnOpenRepo" Style="{StaticResource MiniBtn}" Margin="0,0,8,0" Content="Open the repository"/>
          </WrapPanel>
        </Grid>
      </Grid>

      <!-- footer -->
      <Border Grid.Row="3" Background="#11141C" BorderBrush="#1F2431" BorderThickness="0,1,0,0" CornerRadius="0,0,13,13">
        <DockPanel Margin="30,0,24,0">
          <StackPanel DockPanel.Dock="Right" Orientation="Horizontal" VerticalAlignment="Center">
            <Button x:Name="BtnCancelRun" Style="{StaticResource Btn}" Margin="8,0,0,0" Content="Cancel run" Visibility="Collapsed"/>
            <Button x:Name="BtnRetry" Style="{StaticResource Btn}" Margin="8,0,0,0" Content="Retry from the failed step" Visibility="Collapsed"/>
            <Button x:Name="BtnBack" Style="{StaticResource Btn}" Margin="8,0,0,0" Content="Back"/>
            <Button x:Name="BtnNext" Style="{StaticResource AccentBtn}" Margin="8,0,0,0" Content="Next" MinWidth="120"/>
          </StackPanel>
          <TextBlock x:Name="FooterInfo" VerticalAlignment="Center" Foreground="#8C93A8" FontSize="12" TextTrimming="CharacterEllipsis"/>
        </DockPanel>
      </Border>
    </Grid>
  </Border>
</Window>
'@

$Win = [Windows.Markup.XamlReader]::Load((New-Object System.Xml.XmlNodeReader $Xaml))
$Names = @('RootBorder', 'TitleBar', 'DemoBadge', 'BtnMin', 'BtnClose', 'Stepper', 'PageWelcome', 'PagePaths', 'PageOptions',
           'PageRun', 'PageDone', 'WelcomeConfig', 'WelcomeTable', 'BtnAutoAll', 'BtnRecheck', 'PathsSub', 'PathRows',
           'WelcomeBanner', 'WelcomeBannerText', 'WelcomePlayer', 'WelcomeDev', 'BtnModeSwitch', 'WelcomeModeNote', 'PathsTitle',
           'PlayerNote', 'BtnAdvanced', 'AdvPanel', 'AdvRows', 'PlSkate', 'PlWorld', 'PlWorldSub', 'PlForce', 'PlGoofy', 'PlRestart',
           'OptSkateData', 'OptSkateDataSub', 'OptSkateDataCost', 'OptGenerate', 'OptForce', 'OptWorldData', 'OptBuild',
           'OptInstall', 'OptRestart', 'OptSummary', 'OptProblems', 'RunTitle', 'RunOverallInfo', 'RunOverallBar',
           'RunStepTime', 'RunStepTitle', 'RunStepBar', 'RunStepInfo', 'RunOverallPct', 'StepScroll', 'StepList', 'LogPath',
           'BtnLogToggle', 'LogPane', 'LogBox', 'DoneIcon', 'DoneTitle', 'DoneSub', 'DoneTable', 'BtnOpenLog',
           'BtnOpenGenerated', 'BtnOpenBuild', 'BtnOpenSkateData', 'BtnOpenBin', 'BtnOpenRepo', 'BtnCancelRun', 'BtnRetry',
           'BtnBack', 'BtnNext', 'FooterInfo', 'PageDownloads', 'DlNone', 'DlCards')
$U = @{}
$missingNames = @()
foreach ($n in $Names) { $c = $Win.FindName($n); if ($c) { $U[$n] = $c } else { $missingNames += $n } }
if ($missingNames) { throw "XAML: named controls missing: $($missingNames -join ', ')" }

# ---- small XAML helpers ---------------------------------------------------------------------------------------------
$XmlNs = 'xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"'
function New-Frag([string]$s) { [Windows.Markup.XamlReader]::Parse($s.Replace('<ROOT', "<Grid $XmlNs").Replace('</ROOT>', '</Grid>')) }
$IconXaml = @{
    ok      = '<ROOT Width="20" Height="20"><Ellipse Fill="#3DDC97"/><Path Data="M5.6,10.4 L8.7,13.4 L14.4,7.2" Stroke="#0E1016" StrokeThickness="2.2" StrokeStartLineCap="Round" StrokeEndLineCap="Round" StrokeLineJoin="Round"/></ROOT>'
    done    = '<ROOT Width="20" Height="20"><Ellipse Fill="#3DDC97"/><Path Data="M5.6,10.4 L8.7,13.4 L14.4,7.2" Stroke="#0E1016" StrokeThickness="2.2" StrokeStartLineCap="Round" StrokeEndLineCap="Round" StrokeLineJoin="Round"/></ROOT>'
    fail    = '<ROOT Width="20" Height="20"><Ellipse Fill="#FF5D6C"/><Path Data="M7,7 L13,13 M13,7 L7,13" Stroke="#1A0A0C" StrokeThickness="2.2" StrokeStartLineCap="Round" StrokeEndLineCap="Round"/></ROOT>'
    warn    = '<ROOT Width="20" Height="20"><Ellipse Fill="#FFC24B"/><Path Data="M10,5.4 L10,11.2 M10,14.3 L10,14.5" Stroke="#1A1305" StrokeThickness="2.3" StrokeStartLineCap="Round" StrokeEndLineCap="Round"/></ROOT>'
    cancel  = '<ROOT Width="20" Height="20"><Ellipse Fill="#FFC24B"/><Path Data="M7.2,7.2 L12.8,7.2 L12.8,12.8 L7.2,12.8 Z" Fill="#1A1305"/></ROOT>'
    skip    = '<ROOT Width="20" Height="20"><Ellipse Fill="#323949"/><Path Data="M6.5,10 L13.5,10" Stroke="#A2A9BC" StrokeThickness="2" StrokeStartLineCap="Round" StrokeEndLineCap="Round"/></ROOT>'
    empty   = '<ROOT Width="20" Height="20"><Ellipse Fill="#323949"/><Path Data="M6.5,10 L13.5,10" Stroke="#A2A9BC" StrokeThickness="2" StrokeStartLineCap="Round" StrokeEndLineCap="Round"/></ROOT>'
    pending = '<ROOT Width="20" Height="20"><Ellipse Stroke="#3A4152" StrokeThickness="2" Margin="1"/></ROOT>'
    running = '<ROOT Width="20" Height="20"><Ellipse Stroke="#2A3040" StrokeThickness="2.5" Margin="1"/><Path Width="20" Height="20" Data="M10,2.25 A7.75,7.75 0 0 1 17.75,10" Stroke="#FF7A45" StrokeThickness="2.5" StrokeStartLineCap="Round" StrokeEndLineCap="Round" RenderTransformOrigin="0.5,0.5"><Path.RenderTransform><RotateTransform/></Path.RenderTransform><Path.Triggers><EventTrigger RoutedEvent="FrameworkElement.Loaded"><BeginStoryboard><Storyboard RepeatBehavior="Forever"><DoubleAnimation Storyboard.TargetProperty="(UIElement.RenderTransform).(RotateTransform.Angle)" From="0" To="360" Duration="0:0:0.9"/></Storyboard></BeginStoryboard></EventTrigger></Path.Triggers></Path></ROOT>'
}
$IconXaml.checking = $IconXaml.running
function Set-Icon($host_, [string]$state) {
    $host_.Children.Clear()
    $x = $IconXaml[$state]; if (-not $x) { $x = $IconXaml.pending }
    [void]$host_.Children.Add((New-Frag $x))
}
function New-Brush([string]$hex) { $b = New-Object Windows.Media.SolidColorBrush ([Windows.Media.ColorConverter]::ConvertFromString($hex)); $b.Freeze(); $b }
$Brush = @{ Text = New-Brush '#E9ECF3'; Muted = New-Brush '#8C93A8'; Dim = New-Brush '#5B6276'; Ok = New-Brush '#5BE3A8'; Warn = New-Brush '#FFC24B'
            Fail = New-Brush '#FF7D89'; Accent = New-Brush '#FF7A45'; PillOn = New-Brush '#2A1C1A'; PillOff = New-Brush '#00000000' }
function Format-Dur([double]$s) {
    if ($s -lt 0) { return '' }
    $t = [TimeSpan]::FromSeconds([Math]::Round($s))
    if ($t.TotalHours -ge 1) { return ('{0}:{1:00}:{2:00}' -f [int][Math]::Floor($t.TotalHours), $t.Minutes, $t.Seconds) }
    ('{0}:{1:00}' -f $t.Minutes, $t.Seconds)
}
function Format-Est([double]$s) {
    if ($s -lt 60) { return ('~{0:n0} s' -f [Math]::Max(1, $s)) }
    if ($s -lt 3600) { return ('~{0:n0} min' -f ($s / 60)) }
    ('~{0:n1} h' -f ($s / 3600))
}

# ---- state --------------------------------------------------------------------------------------------------------
$S = @{
    Page = 0; Rows = [ordered]@{}; Pending = New-Object System.Collections.ArrayList; Pool = $null; Loaded = @{}
    ExtraKeys = [ordered]@{}; Run = $null; Steps = New-Object System.Collections.ArrayList; StepIndex = @{}
    Queue = New-Object 'System.Collections.Concurrent.ConcurrentQueue[string]'; LogFile = ''; LogWriter = $null
    RunState = 'idle'; Cancelled = $false; FailedStep = ''; LastFrom = ''; LastLine = ''; LogChars = 0; Shots = $null
    Times = @{}; ConfigSavedNote = ''; Mode = 'Player'; Seq = @(0, 1, 5, 3, 4); LarpHidden = $false; StartProblem = ''; PlayerEstimate = ''
    Dl = [ordered]@{}
}
# page index -> page; the order shown is $S.Seq (Downloads, 5, sits before Run)
$Pages = @($U.PageWelcome, $U.PagePaths, $U.PageOptions, $U.PageRun, $U.PageDone, $U.PageDownloads)
if ($Demo) { $U.DemoBadge.Visibility = 'Visible' }

# Every setting of setup.config.example.ps1, in the order the Paths page shows them.
$Settings = @(
    @{ Key = 'GameDir'; Label = 'GTA VI game dump'; Kind = 'folder'; Group = 'Your games'; Hint = 'folder holding game_scarlett_master.exe (1.0.2.1) and the .rpf archives; read only' },
    @{ Key = 'SkateDisc'; Label = 'Skate 3 ISO'; Kind = 'isofolder'; Group = 'Your games'; Hint = 'Skate3.iso: Skate 3 for Xbox 360, dumped from your own disc (or a folder with its extracted files)' },
    @{ Key = 'SkateDataDir'; Label = 'Skate 3 data output'; Kind = 'folder'; Group = 'Your games'; Hint = 'converted assets\ + audio\ (written by the Skate 3 data step; an SK8V conversion works too)' },
    @{ Key = 'LarpBin'; Label = "larp's bin folder"; Kind = 'folder'; Group = 'Game install (larp + VISE)'; Hint = 'install target; VISE must be installed there' },
    @{ Key = 'Launcher'; Label = 'Game launcher'; Kind = 'file'; Filter = 'Launchers (*.cmd;*.bat;*.exe)|*.cmd;*.bat;*.exe|All files|*.*'; Group = 'Game install (larp + VISE)'; Hint = 'used only to restart the game after an install' },
    @{ Key = 'ViseDir'; Label = 'VISE checkout'; Kind = 'folder'; Group = 'Build tools'; Hint = 'its sdk\include holds vise.h' },
    @{ Key = 'Vicerpf'; Label = 'vicerpf.exe'; Kind = 'file'; Filter = 'vicerpf.exe|vicerpf.exe|Programs (*.exe)|*.exe'; Group = 'Build tools'; Hint = 'RPF9 archive tool (cargo build --release in its checkout)' },
    @{ Key = 'Python'; Label = 'Python 3.12+'; Kind = 'file'; Filter = 'python.exe|python.exe|Programs (*.exe)|*.exe'; Group = 'Build tools'; Hint = 'a real python.exe (not the Microsoft Store stub); stdlib only' },
    @{ Key = 'CMake'; Label = 'CMake 3.24+'; Kind = 'file'; Filter = 'cmake.exe|cmake.exe|Programs (*.exe)|*.exe'; Group = 'Build tools'; Hint = "Visual Studio Build Tools ship one; 'cmake' = from PATH" },
    @{ Key = 'Generator'; Label = 'CMake generator'; Kind = 'text'; Group = 'Build tools'; Hint = 'Visual Studio 18 2026 (tested) or Visual Studio 17 2022' },
    @{ Key = 'Cargo'; Label = 'cargo (Rust)'; Kind = 'file'; Filter = 'cargo.exe|cargo.exe|Programs (*.exe)|*.exe'; Group = 'Build tools'; Hint = 'rustup installs the pinned toolchain on first use' },
    @{ Key = 'SkatePython'; Label = 'Python for Skate data'; Kind = 'file'; Filter = 'python.exe|python.exe|Programs (*.exe)|*.exe'; Group = 'Advanced (optional)'; Hint = 'needs numpy + Pillow; empty = the Python above' },
    @{ Key = 'SkateDonorDir'; Label = 'Donor engine checkout'; Kind = 'folder'; Group = 'Advanced (optional)'; Hint = 'skate-3-rust-engine at cb79689; empty = from the Downloads page' },
    @{ Key = 'SkateXma'; Label = 'skate-xma.exe'; Kind = 'file'; Filter = 'skate-xma.exe|skate-xma.exe|Programs (*.exe)|*.exe'; Group = 'Advanced (optional)'; Hint = 'audio decoder; empty = built from SK8V source (the Downloads page)' },
    @{ Key = 'BackupDir'; Label = 'Backup folder'; Kind = 'folder'; Group = 'Advanced (optional)'; Hint = "replaced files and old logs; empty = <repo>\backups" },
    @{ Key = 'GeneratedDir'; Label = 'Generated folder'; Kind = 'folder'; Group = 'Advanced (optional)'; Hint = 'generator output; empty = <repo>\generated' }
)
$Findable = @('GameDir', 'Vicerpf', 'Python', 'CMake', 'Generator', 'Cargo', 'ViseDir', 'SkateDisc', 'SkateDataDir', 'LarpBin', 'Launcher', 'SkatePython')

# ---- configuration: read, write -------------------------------------------------------------------------------------
function Read-RawConfig([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return @{} }
    try { $h = & $path; if ($h -is [hashtable]) { return $h } } catch { }
    @{}
}
function Format-ConfigValue([string]$v) {
    foreach ($e in @('LOCALAPPDATA', 'APPDATA', 'USERPROFILE')) {
        $base = [Environment]::GetEnvironmentVariable($e)
        if ($base -and $v -and $v.StartsWith($base, [StringComparison]::OrdinalIgnoreCase) -and ($v.Length -eq $base.Length -or $v[$base.Length] -eq '\')) {
            $rest = $v.Substring($base.Length) -replace '([`"$])', '`$1'
            return "`"`$env:$e$rest`""
        }
    }
    "'" + ($v -replace "'", "''") + "'"
}
# setup.config.ps1 in the example's layout (its comments kept), the chosen values filled in; keys the example does not
# know (from an older configuration) are kept at the end.
function Save-Config([hashtable]$values) {
    $lines = [IO.File]::ReadAllLines($ExamplePath)
    $out = New-Object System.Collections.Generic.List[string]
    $out.Add("# Written by the setup wizard (Setup - Player / Developer.cmd) on $(Get-Date -Format 'yyyy-MM-dd HH:mm'); edit it here or run the wizard again.")
    $seen = @{}
    foreach ($l in $lines) {
        if ($l -match '^(\s*)(\w+)(\s*)=(\s*)(.*)$' -and $values.Contains($Matches[2])) {
            $k = $Matches[2]; $seen[$k] = $true
            $out.Add("$($Matches[1])$k$($Matches[3])= $(Format-ConfigValue $values[$k])")
        } elseif ($l -eq '}') {
            $extra = @($S.ExtraKeys.Keys | Where-Object { -not $seen.ContainsKey($_) })
            if ($extra) {
                $out.Add('')
                $out.Add('    # Kept from the previous setup.config.ps1 (not used by this version of setup.ps1):')
                foreach ($k in $extra) { $out.Add(('    {0,-12} = {1}' -f $k, (Format-ConfigValue "$($S.ExtraKeys[$k])"))) }
            }
            $out.Add($l)
        } else { $out.Add($l) }
    }
    [IO.File]::WriteAllLines($ConfigPath, $out, (New-Object Text.UTF8Encoding $false))
}
function Get-Values {
    $h = [ordered]@{}
    foreach ($k in $S.Rows.Keys) { $h[$k] = $S.Rows[$k].Box.Text.Trim() }
    $h
}

# ---- Paths page: rows ---------------------------------------------------------------------------------------------
function Add-GroupHeader([string]$title, $panel) {
    $t = New-Object Windows.Controls.TextBlock
    $t.Text = $title.ToUpperInvariant(); $t.FontSize = 11.5; $t.FontWeight = 'Bold'; $t.Foreground = $Brush.Accent
    $t.Margin = '4,12,0,8'
    [void]$panel.Children.Add($t)
}
# Player mode shows three rows (larp's folder only when it was not found), the rest under Advanced; Dev shows all.
$PlayerMain = @('GameDir', 'SkateDisc', 'LarpBin')
$PlayerAdv = @('SkateDataDir', 'Vicerpf', 'Python', 'Launcher', 'BackupDir', 'GeneratedDir')
function Set-Layout {
    foreach ($r in $S.Rows.Values) { $p = $r.Root.Parent; if ($p) { [void]$p.Children.Remove($r.Root) } }
    $U.PathRows.Children.Clear(); $U.AdvRows.Children.Clear()
    if ($S.Mode -eq 'Player') {
        foreach ($k in $PlayerMain) { if ($k -eq 'LarpBin' -and $S.LarpHidden) { continue }; [void]$U.PathRows.Children.Add($S.Rows[$k].Root) }
        Add-GroupHeader 'Folders and tools' $U.AdvRows
        $adv = @($PlayerAdv); if ($S.LarpHidden) { $adv = @('LarpBin') + $adv }
        foreach ($k in $adv) { [void]$U.AdvRows.Children.Add($S.Rows[$k].Root) }
        $U.BtnAdvanced.Visibility = 'Visible'
        $U.PlayerNote.Visibility = if ($S.LarpHidden) { 'Visible' } else { 'Collapsed' }
        $U.PathsTitle.Text = 'Your games'
        $U.PathsSub.Text = 'Usually found for you. Fix anything marked red, then press Install. Everything else is under Advanced.'
        $U.BtnRecheck.Visibility = 'Collapsed'
    } else {
        $group = ''
        foreach ($def in $Settings) {
            if ($def.Group -ne $group) { $group = $def.Group; Add-GroupHeader $group $U.PathRows }
            [void]$U.PathRows.Children.Add($S.Rows[$def.Key].Root)
        }
        $U.BtnAdvanced.Visibility = 'Collapsed'; $U.AdvPanel.Visibility = 'Collapsed'; $U.PlayerNote.Visibility = 'Collapsed'
        $U.PathsTitle.Text = 'Where things are'
        $U.PathsSub.Text = 'Pick each folder or file. Every row is checked as you type, with the same checks setup.ps1 runs.'
        $U.BtnRecheck.Visibility = 'Visible'
    }
}
function Update-Welcome {
    $player = $S.Mode -eq 'Player'
    $U.WelcomePlayer.Visibility = if ($player) { 'Visible' } else { 'Collapsed' }
    $U.WelcomeDev.Visibility = if ($player) { 'Collapsed' } else { 'Visible' }
    $U.BtnModeSwitch.Content = if ($player) { "Developer setup $([char]0x203A)" } else { "$([char]0x2039) Player setup" }
    $U.WelcomeModeNote.Text = if ($player) { 'Building from source? The developer setup has every path and option (Visual Studio, CMake, Rust).' } else { 'Just want to play? The player setup needs no compilers.' }
    if ($player -and -not $HavePrebuilt) {
        $U.WelcomeBanner.Visibility = 'Visible'
        $U.WelcomeBannerText.Text = "This folder is a source checkout: the prebuilt plugin (bin\vise-skate.asi, bin\SkateVRuntime.dll, bin\xex_image.exe, bin\skate-xma.exe) is not here. Use the release zip, or switch to the developer setup to build it."
    } else { $U.WelcomeBanner.Visibility = 'Collapsed' }
}
function Switch-Mode([string]$m) {
    $S.Mode = $m
    $S.Seq = if ($m -eq 'Player') { @(0, 1, 5, 3, 4) } else { @(0, 1, 2, 5, 3, 4) }
    Set-Layout
    Update-Welcome
    foreach ($k in 'Python', 'SkateDonorDir', 'SkateXma', 'SkateDisc', 'SkateDataDir', 'SkatePython') { Start-Check $k }
    Show-Page 0
}
function Add-SettingRow($def) {
    $buttons = switch ($def.Kind) {
        'folder'    { '<Button x:Name="B1" Style="{DynamicResource MiniBtn}" Content="Browse&#x2026;"/>' }
        'file'      { '<Button x:Name="B1" Style="{DynamicResource MiniBtn}" Content="Browse&#x2026;"/>' }
        'isofolder' { '<Button x:Name="B1" Style="{DynamicResource MiniBtn}" Content="ISO&#x2026;"/><Button x:Name="B2" Style="{DynamicResource MiniBtn}" Content="Folder&#x2026;"/>' }
        default     { '' }
    }
    $auto = if ($def.Key -in $Findable) { '<Button x:Name="BA" Style="{DynamicResource MiniBtn}" Content="Auto" ToolTip="Look for it in the usual places"/>' } else { '' }
    # SkatePython: a one-click pip install of the donor tools' packages, shown only while the check reports them missing
    $pip = if ($def.Key -eq 'SkatePython') { '<Button x:Name="BP" Grid.Row="1" Grid.Column="3" Style="{DynamicResource MiniBtn}" Margin="0,5,0,0" HorizontalAlignment="Right" Visibility="Collapsed" Content="Install numpy + Pillow" ToolTip="Runs: python -m pip install numpy==2.2.6 Pillow==11.3.0 (into the Python shown here)"/>' } else { '' }
    $span = if ($pip) { 1 } else { 2 }
    $x = @"
<Border $XmlNs Background="#171B25" BorderBrush="#262C3A" BorderThickness="1" CornerRadius="10" Padding="14,10" Margin="0,0,0,8">
  <Grid>
    <Grid.ColumnDefinitions><ColumnDefinition Width="32"/><ColumnDefinition Width="190"/><ColumnDefinition Width="*"/><ColumnDefinition Width="Auto"/></Grid.ColumnDefinitions>
    <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
    <Grid x:Name="Icon" Width="20" Height="20" HorizontalAlignment="Left" VerticalAlignment="Center"/>
    <StackPanel Grid.Column="1" VerticalAlignment="Center" Margin="0,0,10,0">
      <TextBlock x:Name="Lbl" FontWeight="SemiBold"/>
      <TextBlock x:Name="KeyName" FontSize="11" Foreground="#5B6276" FontFamily="Cascadia Mono, Consolas"/>
    </StackPanel>
    <TextBox x:Name="Box" Grid.Column="2" Style="{DynamicResource PathBox}"/>
    <StackPanel Grid.Column="3" Orientation="Horizontal" VerticalAlignment="Center">$buttons$auto</StackPanel>
    <TextBlock x:Name="Status" Grid.Row="1" Grid.Column="2" Grid.ColumnSpan="$span" FontSize="11.5" Margin="2,5,0,0" Foreground="#8C93A8" TextTrimming="CharacterEllipsis"/>
    $pip
  </Grid>
</Border>
"@
    $b = [Windows.Markup.XamlReader]::Parse($x)
    $row = [pscustomobject]@{ Key = $def.Key; Def = $def; Root = $b; Icon = $b.FindName('Icon'); Box = $b.FindName('Box'); Status = $b.FindName('Status')
                              State = 'pending'; Checked = $null; DirtyAt = $null; Value = $null; Finding = $false; Pip = $b.FindName('BP') }
    if ($row.Pip) { $row.Pip.Add_Click({ Start-PipInstall }) }
    $b.FindName('Lbl').Text = $def.Label
    $b.FindName('KeyName').Text = $def.Key
    $row.Box.Tag = $def.Key
    $row.Box.ToolTip = $def.Hint
    $row.Status.Text = $def.Hint
    foreach ($bn in 'B1', 'B2', 'BA') {
        $btn = $b.FindName($bn)
        if (-not $btn) { continue }
        $btn.Tag = "$bn|$($def.Key)"
        $btn.Add_Click({ param($sender, $e) Invoke-RowButton $sender.Tag })
    }
    $row.Box.Add_TextChanged({ param($sender, $e) $r = $S.Rows[$sender.Tag]; $r.DirtyAt = Get-Date; Set-Icon $r.Icon 'checking'; $r.Status.Foreground = $Brush.Muted })
    Set-Icon $row.Icon 'pending'
    $S.Rows[$def.Key] = $row
}
function Get-StartDir([string]$v) {
    if (-not $v) { return $Repo }
    if (Test-Path -LiteralPath $v -PathType Container) { return $v }
    $p = Split-Path $v
    if ($p -and (Test-Path -LiteralPath $p)) { return $p }
    $Repo
}
function Select-Folder([string]$title, [string]$start) {
    $hwnd = (New-Object Windows.Interop.WindowInteropHelper $Win).Handle
    if ($script:HavePicker) {
        try { return [VsSetup.FolderPicker]::Pick($hwnd, $title, $start) } catch { }
    }
    Add-Type -AssemblyName System.Windows.Forms
    $d = New-Object System.Windows.Forms.FolderBrowserDialog
    $d.Description = $title; $d.SelectedPath = $start
    if ($d.ShowDialog() -eq 'OK') { return $d.SelectedPath }
    $null
}
function Select-File([string]$title, [string]$filter, [string]$start) {
    $d = New-Object Microsoft.Win32.OpenFileDialog
    $d.Title = $title; $d.Filter = $filter; $d.CheckFileExists = $true
    if ($start -and (Test-Path -LiteralPath $start -PathType Container)) { $d.InitialDirectory = $start }
    if ($d.ShowDialog($Win)) { return $d.FileName }
    $null
}
function Invoke-RowButton([string]$tag) {
    $bn, $key = $tag -split '\|', 2
    $row = $S.Rows[$key]; $def = $row.Def; $cur = $row.Box.Text.Trim()
    $picked = $null
    switch ($bn) {
        'BA' { Start-Find $key $true; return }
        'B1' {
            if ($def.Kind -eq 'folder') { $picked = Select-Folder "Select: $($def.Label)" (Get-StartDir $cur) }
            elseif ($def.Kind -eq 'isofolder') { $picked = Select-File "Select your Skate 3 ISO" 'Disc images (*.iso)|*.iso|All files|*.*' (Get-StartDir $cur) }
            else { $picked = Select-File "Select: $($def.Label)" $def.Filter (Get-StartDir $cur) }
        }
        'B2' { $picked = Select-Folder 'Select the extracted Skate 3 disc folder (with default.xex)' (Get-StartDir $cur) }
    }
    if ($picked) { $row.Box.Text = $picked }
}

# ---- background checks (a runspace pool: the UI never waits on python / cmake / cargo) -----------------------------
function Start-Pool {
    $S.Pool = [runspacefactory]::CreateRunspacePool(1, 4)
    $S.Pool.Open()
}
function Start-Job2([string]$kind, [string]$key, [string]$value, [scriptblock]$body, [object[]]$argv) {
    $ps = [powershell]::Create()
    $ps.RunspacePool = $S.Pool
    [void]$ps.AddScript($body.ToString())
    foreach ($a in $argv) { [void]$ps.AddArgument($a) }
    [void]$S.Pending.Add([pscustomobject]@{ Kind = $kind; Key = $key; Value = $value; Ps = $ps; Handle = $ps.BeginInvoke() })
}
$CheckBody = { param($checks, $name, $value, $all, $repo, $opt) . $checks; Test-VsSetting $name $value $all $repo $opt }
$FindBody = { param($checks, $name, $all, $repo) . $checks; Find-VsSetting $name $all $repo }
function Get-Opt {
    $sd = if ($S.Mode -eq 'Player') { [bool]$U.PlSkate.IsChecked } else { [bool]$U.OptSkateData.IsChecked }
    @{ SkateData = $sd; Mode = $S.Mode }
}
function Start-Check([string]$key) {
    $row = $S.Rows[$key]; $v = $row.Box.Text.Trim()
    $row.DirtyAt = $null; $row.Value = $v; $row.State = 'checking'
    Set-Icon $row.Icon 'checking'
    $row.Status.Text = 'checking ...'; $row.Status.Foreground = $Brush.Muted
    $all = @{}; $vals = Get-Values; foreach ($k in $vals.Keys) { $all[$k] = $vals[$k] }
    Start-Job2 'check' $key $v $CheckBody @($ChecksPath, $key, $v, $all, $Repo, (Get-Opt))
}
function Start-Find([string]$key, [bool]$explicit) {
    $row = $S.Rows[$key]
    if ($row.Finding) { return }
    $row.Finding = $true
    if ($explicit) { Set-Icon $row.Icon 'checking'; $row.Status.Text = 'looking ...' }
    $all = @{}; $vals = Get-Values; foreach ($k in $vals.Keys) { $all[$k] = $vals[$k] }
    Start-Job2 ($(if ($explicit) { 'find!' } else { 'find' })) $key '' $FindBody @($ChecksPath, $key, $all, $Repo)
}
# The SkatePython row's "Install numpy + Pillow" button: pip into that Python (or the Python row's when it is empty),
# in the background; the row is checked again when pip ends.
$PipBody = { param($py)
    $out = & $py -m pip install --disable-pip-version-check numpy==2.2.6 Pillow==11.3.0 2>&1 | Out-String
    [pscustomobject]@{ Code = $LASTEXITCODE; Text = $out } }
function Start-PipInstall {
    $row = $S.Rows['SkatePython']
    $py = $row.Box.Text.Trim(); if (-not $py) { $py = $S.Rows['Python'].Box.Text.Trim() }; if (-not $py) { $py = 'python' }
    $row.Pip.IsEnabled = $false; $row.Pip.Content = 'Installing ...'
    Set-Icon $row.Icon 'checking'; $row.Status.Text = "pip install numpy Pillow into $py ..."; $row.Status.Foreground = $Brush.Muted
    Start-Job2 'pip' 'SkatePython' $py $PipBody @($py)
}
$Dependents = @{ Generator = @('CMake'); CMake = @('Generator'); Python = @('SkatePython'); SkateDisc = @('SkateDataDir') }
function Receive-Jobs {
    for ($i = $S.Pending.Count - 1; $i -ge 0; $i--) {
        $j = $S.Pending[$i]
        if (-not $j.Handle.IsCompleted) { continue }
        $S.Pending.RemoveAt($i)
        $res = $null
        try { $res = @($j.Ps.EndInvoke($j.Handle)) | Select-Object -Last 1 } catch { $res = $null }
        $j.Ps.Dispose()
        if ($j.Kind -eq 'dl') { Set-DlCard $S.Dl[$j.Key] $res; continue }
        $row = $S.Rows[$j.Key]
        if ($j.Kind -eq 'pip') {
            $row.Pip.IsEnabled = $true; $row.Pip.Content = 'Install numpy + Pillow'
            if ($res -and $res.Code -eq 0) { Start-Check $j.Key }   # the check hides the button once they import
            else {
                $last = if ($res) { (($res.Text -split "`r?`n") | Where-Object { $_.Trim() } | Select-Object -Last 1) } else { 'pip did not run' }
                Set-Icon $row.Icon 'fail'; $row.Status.Foreground = $Brush.Fail
                $row.Status.Text = "pip failed: $last"; $row.Status.ToolTip = if ($res) { $res.Text } else { $null }
            }
            continue
        }
        if ($j.Kind -eq 'check') {
            if ($row.Box.Text.Trim() -ne $j.Value -or $row.DirtyAt) { continue }   # stale: the text changed meanwhile
            if (-not $res) { $res = [pscustomobject]@{ State = 'fail'; Text = 'check failed to run' } }
            $row.State = $res.State
            Set-Icon $row.Icon $res.State
            $row.Status.Text = $res.Text
            $row.Status.ToolTip = $res.Text
            if ($row.Pip) { $row.Pip.Visibility = if ($res.Text -match 'lacks numpy') { 'Visible' } else { 'Collapsed' } }
            $row.Status.Foreground = switch ($res.State) { 'ok' { $Brush.Ok } 'warn' { $Brush.Warn } 'fail' { $Brush.Fail } default { $Brush.Muted } }
            if ($S.Mode -eq 'Player') {
                # larp found: tuck its row under Advanced and say so; not found: show it with the other two
                if ($j.Key -eq 'LarpBin') {
                    $hide = $res.State -eq 'ok'
                    if ($hide) { $U.PlayerNote.Text = "larp with VISE found: $($j.Value)  (change it under Advanced)" }
                    if ($hide -ne [bool]$S.LarpHidden) { $S.LarpHidden = $hide; Set-Layout }
                }
                if ($j.Key -eq 'SkateDisc' -and $res.State -eq 'ok' -and -not $S.Rows.SkateDataDir.Box.Text.Trim()) { Start-Find 'SkateDataDir' $false }
            }
            Update-Options
        } else {
            $row.Finding = $false
            if ($res -and ($j.Kind -eq 'find!' -or -not $row.Box.Text.Trim())) { $row.Box.Text = "$res" }
            elseif ($j.Kind -eq 'find!') { $row.DirtyAt = Get-Date; $row.Status.Text = 'not found automatically: use Browse' }
        }
    }
    # debounced checks of edited rows (450 ms after the last keystroke), plus the rows that depend on them
    $now = Get-Date
    foreach ($row in @($S.Rows.Values)) {
        if ($row.DirtyAt -and ($now - $row.DirtyAt).TotalMilliseconds -ge 450) {
            Start-Check $row.Key
            foreach ($d in @($Dependents[$row.Key])) { if ($d -and $S.Rows.Contains($d) -and -not $S.Rows[$d].DirtyAt) { Start-Check $d } }
        }
    }
}

# ---- Options page ---------------------------------------------------------------------------------------------------
function Get-PlanEstimate {
    # the plan estimates of setup.ps1 (measured in the 2026-12-10 release test, Rust generators)
    $names = if (Test-Path (Join-Path (Get-GenDir) 'work\names.txt')) { 0 } else { 200 }
    if ($S.Mode -eq 'Player') {
        $t = 5 + $names + 5 + 5 + 5 + 90 + 80 + 60  # board model, catalogue, ramps, previews, park rails, install
        if ($U.PlSkate.IsChecked) { $t += 60 + 300 }
        if ($U.PlWorld.IsChecked) { $t += 15 + 360 + 120 + 10 }
        return $t
    }
    $t = 5 + $names
    if ($U.OptBuild.IsChecked) { $t += 420 + 120 }
    if ($U.OptSkateData.IsChecked) { $t += 300 }
    if ($U.OptGenerate.IsChecked) { $t += 120 + 90 + 5 + 5 + 5 + 90 + 80 }
    if ($U.OptGenerate.IsChecked -and $U.OptWorldData.IsChecked) { $t += 15 + 360 + 120 + 10 }
    if ($U.OptInstall.IsChecked) { $t += 60 }
    $t
}
function Get-Required {
    if ($S.Mode -eq 'Player') {
        $req = @('GameDir', 'Vicerpf', 'LarpBin')
        if ($U.PlSkate.IsChecked) { $req += @('Python', 'SkateDisc', 'SkateDataDir', 'SkateDonorDir') }  # Python: the Skate 3 conversion only
        return $req
    }
    $req = @('GameDir', 'Vicerpf', 'Python', 'CMake', 'Cargo', 'ViseDir')
    if ($U.OptBuild.IsChecked) { $req += 'Generator' }
    if ($U.OptSkateData.IsChecked) { $req += @('SkateDisc', 'SkateDataDir', 'SkatePython', 'SkateDonorDir', 'SkateXma') }
    if ($U.OptInstall.IsChecked) { $req += 'LarpBin' }
    $req
}
function Update-Options {
    $U.OptForce.IsEnabled = [bool]$U.OptGenerate.IsChecked
    $U.OptWorldData.IsEnabled = [bool]$U.OptGenerate.IsChecked
    $U.OptRestart.IsEnabled = [bool]$U.OptInstall.IsChecked
    $bad = @(); $busy = @()
    foreach ($k in (Get-Required)) {
        $r = $S.Rows[$k]
        if ($r.State -eq 'fail') { $bad += "$($r.Def.Label): $($r.Status.Text)" }
        elseif ($r.State -in 'pending', 'checking' -or $r.DirtyAt) { $busy += $r.Def.Label }
    }
    $est = Get-PlanEstimate
    $disk = 1.0 + $(if ($U.OptSkateData.IsChecked) { 2 } else { 0 }) + $(if ($U.OptGenerate.IsChecked -and $U.OptWorldData.IsChecked) { 2 } else { 0 })
    $U.OptSummary.Text = "Estimate: $(Format-Est $est) on a first run, about $disk GB on disk."
    if ($bad) { $U.OptProblems.Text = "Fix on the Paths page first:`n  " + ($bad -join "`n  ") }
    elseif ($busy) { $U.OptProblems.Text = "Still checking: $($busy -join ', ')" }
    else { $U.OptProblems.Text = '' }
    if ($S.Mode -eq 'Player' -and -not $HavePrebuilt) { $bad += 'the prebuilt plugin is missing (bin\): use the release zip or the developer setup' }
    $S.CanStart = -not $bad -and -not $busy
    $S.StartProblem = if ($bad) { "Fix first: $($bad[0])" + $(if ($bad.Count -gt 1) { " (+$($bad.Count - 1) more)" } else { '' }) } elseif ($busy) { "Checking: $($busy -join ', ') ..." } else { '' }
    if ($S.Mode -eq 'Player') {
        $diskP = 0.3 + $(if ($U.PlSkate.IsChecked) { 2 } else { 0 }) + $(if ($U.PlWorld.IsChecked) { 2 } else { 0 })
        $S.PlayerEstimate = "about $(Format-Est $est) and $diskP GB the first time"
    }
    if ($S.Page -eq 5) { Update-Downloads }
    if ($S.Page -in 1, 2, 5) { Update-Footer }
}

# ---- Downloads page: one card per downloads.json item (tools\setup-checks.ps1 checks, fetches, copies) ---------------
function Get-GenDir { $g = $S.Rows.GeneratedDir.Box.Text.Trim(); if ($g) { $g } else { Join-Path $Repo 'generated' } }
# The items this run needs, as setup.ps1 decides: the donor for Skate data (unless SkateDonorDir), SK8V for a Dev
# skate-xma build (unless SkateXma or already built), the portable Python + wheels when the player found no Python.
function Get-NeededDownloads {
    $player = $S.Mode -eq 'Player'
    $sd = if ($player) { [bool]$U.PlSkate.IsChecked } else { [bool]$U.OptSkateData.IsChecked }
    # vicerpf's name list: built once into <generated>\work\names.txt (setup's names step) from this download
    $ids = @(if (-not (Test-Path (Join-Path (Get-GenDir) 'work\names.txt'))) { 'names' })
    if ($sd -and -not $S.Rows.SkateDonorDir.Box.Text.Trim()) { $ids += 'donor' }
    $xmaBuilt = Test-Path (Join-Path (Get-GenDir) 'work\skate-xma\target\release\skate-xma.exe')
    if (-not $player -and $sd -and -not $S.Rows.SkateXma.Box.Text.Trim() -and (-not $xmaBuilt -or $U.OptForce.IsChecked)) { $ids += 'sk8v' }
    if ($player -and $sd -and $S.Rows.Python.State -eq 'warn') { $ids += @('python', 'numpy', 'pillow') }
    $ids
}
function Get-DlProblem {
    $c = @(Get-NeededDownloads | ForEach-Object { $S.Dl[$_] })
    $bad = @($c | Where-Object { $_.State -ne 'ok' } | ForEach-Object { $_.Item.name })
    if ($bad) { "Needed first: $($bad -join ', ')" } else { '' }
}
$DlBody = { param($checks, $repo, $id, $src, $fetch, $prog, $gen) . $checks
    $it = Get-VsDownload $repo $id
    try {
        if ($fetch) { return Save-VsDownload $repo $it $prog }
        if ($src) {
            $dst = Get-VsDownloadPath $repo $it
            New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
            if ([IO.Path]::GetFullPath($src) -ne $dst) { Copy-Item -LiteralPath $src -Destination $dst -Force }
            return Test-VsDownload $repo $it
        }
        Get-VsDownloadState $repo $it $gen
    } catch { [pscustomobject]@{ State = 'error'; Text = "failed: $($_.Exception.Message)" } } }
function Start-DlJob($c, [string]$src = '', [bool]$fetch = $false) {
    $c.Busy = $true; $c.State = 'checking'
    Set-Icon $c.Icon 'running'; $c.Status.Foreground = $Brush.Muted
    $c.Status.Text = if ($fetch) { "downloading $($c.Item.url) ..." } elseif ($src) { "copying $src into downloads\ ..." } else { 'checking ...' }
    $c.BD.IsEnabled = $false; $c.BH.IsEnabled = $false
    $c.Prog = [hashtable]::Synchronized(@{ Bytes = 0L; Total = 0L })
    Start-Job2 'dl' $c.Item.id '' $DlBody @($ChecksPath, $Repo, $c.Item.id, $src, $fetch, $c.Prog, (Get-GenDir))
    Update-Footer
}
function Set-DlCard($c, $res) {
    $c.Busy = $false
    if (-not $res) { $res = [pscustomobject]@{ State = 'error'; Text = 'the check did not run' } }
    $c.State = $res.State
    Set-Icon $c.Icon $(switch ($res.State) { 'ok' { 'ok' } 'missing' { 'warn' } default { 'fail' } })
    $c.Status.Text = $res.Text; $c.Status.ToolTip = $res.Text
    $c.Status.Foreground = switch ($res.State) { 'ok' { $Brush.Ok } 'missing' { $Brush.Warn } default { $Brush.Fail } }
    $c.BD.IsEnabled = $true; $c.BH.IsEnabled = $true
    Update-Footer
}
function Add-DlCard($it) {
    $x = @"
<Border $XmlNs Background="#171B25" BorderBrush="#262C3A" BorderThickness="1" CornerRadius="10" Padding="14,10" Margin="0,0,0,8">
  <Grid>
    <Grid.ColumnDefinitions><ColumnDefinition Width="32"/><ColumnDefinition Width="*"/><ColumnDefinition Width="Auto"/></Grid.ColumnDefinitions>
    <Grid x:Name="Icon" Width="20" Height="20" HorizontalAlignment="Left" VerticalAlignment="Top" Margin="0,1,0,0"/>
    <StackPanel Grid.Column="1" Margin="0,0,10,0">
      <TextBlock x:Name="Nm" FontWeight="SemiBold"/>
      <TextBlock x:Name="What" Foreground="#B4BACB" FontSize="12" TextWrapping="Wrap" Margin="0,2,0,0"/>
      <TextBlock FontSize="12" TextWrapping="Wrap" Margin="0,3,0,0" Foreground="#8C93A8"><Hyperlink x:Name="LProj" Foreground="#FFA340">project page</Hyperlink><Run x:Name="Sep" Text="  &#x00B7;  "/><Hyperlink x:Name="LVer" Foreground="#FFA340"><Run x:Name="Ver"/></Hyperlink><Run Text="  &#x00B7;  "/><Run x:Name="Lic"/></TextBlock>
      <TextBlock x:Name="Status" FontSize="11.5" Margin="0,4,0,0" Foreground="#8C93A8" TextWrapping="Wrap"/>
    </StackPanel>
    <StackPanel x:Name="Btns" Grid.Column="2" Orientation="Horizontal" VerticalAlignment="Top">
      <Button x:Name="BD" Style="{DynamicResource MiniBtn}" Content="Download"/>
      <Button x:Name="BO" Style="{DynamicResource MiniBtn}" Content="Open link" ToolTip="Opens the download in your browser"/>
      <Button x:Name="BH" Style="{DynamicResource MiniBtn}" Content="I have it&#x2026;" ToolTip="Pick the file you downloaded: it is copied into downloads\ and checked"/>
    </StackPanel>
  </Grid>
</Border>
"@
    $b = [Windows.Markup.XamlReader]::Parse($x)
    $c = [pscustomobject]@{ Item = $it; Root = $b; Icon = $b.FindName('Icon'); Status = $b.FindName('Status'); BD = $b.FindName('BD'); BH = $b.FindName('BH')
                            State = 'pending'; Busy = $false; Prog = $null }
    $b.FindName('Nm').Text = $it.name
    $b.FindName('What').Text = "$($it.what) $($it.why)"
    $b.FindName('Ver').Text = "version: $($it.version)"
    $b.FindName('Lic').Text = "licence: $($it.licence)"
    $b.FindName('LProj').Tag = $it.project
    $b.FindName('LVer').Tag = $it.versionUrl
    if (-not $it.versionUrl) { $b.FindName('LVer').IsEnabled = $false }
    foreach ($h in $b.FindName('LProj'), $b.FindName('LVer')) { $h.Add_Click({ param($sender, $e) if ($sender.Tag) { Start-Process $sender.Tag } }) }
    if ($it.info) {
        $b.FindName('Btns').Visibility = 'Collapsed'; Set-Icon $c.Icon 'skip'; $c.State = 'info'
        $c.Status.Text = 'fetched by cargo / rustup while building (not staged in downloads\)'
    } else {
        Set-Icon $c.Icon 'pending'
        $b.FindName('BO').Tag = $it.url
        $b.FindName('BO').Add_Click({ param($sender, $e) Start-Process $sender.Tag })
        $c.BD.Tag = $it.id; $c.BH.Tag = $it.id
        $c.BD.Add_Click({ param($sender, $e) Start-DlJob $S.Dl[$sender.Tag] '' $true })
        $c.BH.Add_Click({ param($sender, $e)
            $d = $S.Dl[$sender.Tag]; $ext = [IO.Path]::GetExtension($d.Item.file)
            $p = Select-File "Select $($d.Item.file)" "$($d.Item.file)|*$ext|All files|*.*" (Join-Path $env:USERPROFILE 'Downloads')
            if ($p) { Start-DlJob $d $p } })
    }
    $S.Dl[$it.id] = $c
    [void]$U.DlCards.Children.Add($b)
}
# Shows the needed cards (and the Dev info rows); $recheck = check the shown ones again (files may have changed).
function Update-Downloads([bool]$recheck = $false) {
    $need = @(Get-NeededDownloads)
    foreach ($c in $S.Dl.Values) {
        $show = if ($c.Item.info) { $S.Mode -eq 'Dev' } else { $c.Item.id -in $need }
        $c.Root.Visibility = if ($show) { 'Visible' } else { 'Collapsed' }
        if ($show -and -not $c.Item.info -and -not $c.Busy -and ($recheck -or $c.State -eq 'pending')) { Start-DlJob $c }
    }
    $S.DlInfoHead.Visibility = if ($S.Mode -eq 'Dev') { 'Visible' } else { 'Collapsed' }
    $U.DlNone.Visibility = if ($need) { 'Collapsed' } else { 'Visible' }
}
function Update-DlProgress {
    foreach ($c in $S.Dl.Values) {
        if (-not $c.Busy -or -not $c.Prog.Bytes) { continue }
        $tot = if ($c.Prog.Total -gt 0) { $c.Prog.Total } else { $c.Item.size }
        $c.Status.Text = 'downloading: {0:n1} of {1:n1} MB' -f ($c.Prog.Bytes / 1MB), ($tot / 1MB)
    }
}

# ---- Run page -------------------------------------------------------------------------------------------------------
function Write-Log([string]$line) {
    $S.LogBuffer.AppendLine($line) | Out-Null
    if ($S.LogWriter) { $S.LogWriter.WriteLine($line) }
}
function Clear-Steps { $U.StepList.Children.Clear(); $S.Steps.Clear(); $S.StepIndex = @{} }
function Add-Step([string]$id, [string]$title, [double]$est) {
    $x = @"
<Border $XmlNs CornerRadius="8" Padding="10,7" Margin="0,0,0,2" Background="Transparent">
  <Grid>
    <Grid.ColumnDefinitions><ColumnDefinition Width="32"/><ColumnDefinition Width="*"/><ColumnDefinition Width="Auto"/></Grid.ColumnDefinitions>
    <Grid x:Name="Icon" Width="20" Height="20" HorizontalAlignment="Left" VerticalAlignment="Center"/>
    <StackPanel Grid.Column="1" VerticalAlignment="Center">
      <TextBlock x:Name="Title" FontSize="13"/>
      <TextBlock x:Name="Sub" FontSize="11.5" Foreground="#8C93A8" TextTrimming="CharacterEllipsis" Visibility="Collapsed"/>
    </StackPanel>
    <TextBlock x:Name="Time" Grid.Column="2" FontSize="12" Foreground="#5B6276" VerticalAlignment="Center" Margin="12,0,4,0" FontFamily="Cascadia Mono, Consolas"/>
  </Grid>
</Border>
"@
    $b = [Windows.Markup.XamlReader]::Parse($x)
    $st = [pscustomobject]@{ Id = $id; Title = $title; Est = $est; State = 'pending'; T0 = $null; Secs = 0.0; Pct = -1.0; Msg = ''
                             Root = $b; Icon = $b.FindName('Icon'); TitleT = $b.FindName('Title'); Sub = $b.FindName('Sub'); Time = $b.FindName('Time') }
    $st.TitleT.Text = $title; $st.TitleT.Foreground = $Brush.Muted
    $st.Time.Text = Format-Est $est
    Set-Icon $st.Icon 'pending'
    $S.StepIndex[$id] = $S.Steps.Count
    [void]$S.Steps.Add($st)
    [void]$U.StepList.Children.Add($b)
}
function Get-Step([string]$id) { if ($S.StepIndex.ContainsKey($id)) { $S.Steps[$S.StepIndex[$id]] } }
function Set-StepState($st, [string]$state, [string]$msg = '', [double]$secs = -1) {
    $st.State = $state
    if ($secs -ge 0) { $st.Secs = $secs }
    $iconState = $state
    switch ($state) {
        'running' {
            $st.T0 = Get-Date; $st.Pct = -1; $st.TitleT.Foreground = $Brush.Text; $st.TitleT.FontWeight = 'SemiBold'
            $st.Root.Background = New-Brush '#1E2230'
            $st.Root.BringIntoView()
        }
        'done' { $st.TitleT.Foreground = $Brush.Text; $st.TitleT.FontWeight = 'Normal'; $st.Root.Background = $Brush.PillOff; $st.Time.Text = Format-Dur $st.Secs; $st.Time.Foreground = $Brush.Ok }
        'skip' { $st.TitleT.Foreground = $Brush.Muted; $st.TitleT.FontWeight = 'Normal'; $st.Root.Background = $Brush.PillOff; $st.Time.Text = 'skipped'; $st.Time.Foreground = $Brush.Dim }
        'fail' { $st.TitleT.Foreground = $Brush.Fail; $st.TitleT.FontWeight = 'SemiBold'; $st.Root.Background = New-Brush '#2A1A20'; $st.Time.Text = "failed $(Format-Dur $st.Secs)"; $st.Time.Foreground = $Brush.Fail }
        'cancel' { $st.TitleT.Foreground = $Brush.Warn; $st.Root.Background = $Brush.PillOff; $st.Time.Text = 'cancelled'; $st.Time.Foreground = $Brush.Warn }
    }
    if ($msg -and $state -ne 'running') { $st.Sub.Text = $msg; $st.Sub.Visibility = 'Visible'; $st.Sub.Foreground = $(if ($state -eq 'fail') { $Brush.Fail } else { $Brush.Muted }) }
    elseif ($state -eq 'running') { $st.Sub.Visibility = 'Collapsed' }
    Set-Icon $st.Icon $iconState
}
function Get-RunningStep { foreach ($st in $S.Steps) { if ($st.State -eq 'running') { return $st } } $null }
function Update-RunTimes {
    if (-not $S.Run) { return }
    $now = Get-Date
    $elapsed = ($now - $S.Run.T0).TotalSeconds
    $total = 0.0; $doneW = 0.0; $remain = 0.0
    $cur = Get-RunningStep
    foreach ($st in $S.Steps) {
        $total += $st.Est
        switch ($st.State) {
            { $_ -in 'done', 'skip' } { $doneW += $st.Est }
            'running' {
                $e = ($now - $st.T0).TotalSeconds
                if ($st.Pct -gt 2) { $doneW += $st.Est * $st.Pct / 100; $left = $e * (100 - $st.Pct) / $st.Pct }
                else { $doneW += [Math]::Min($st.Est * 0.9, $e) ; $left = [Math]::Max($st.Est - $e, 0) }
                $remain += $left
                $st.Time.Text = if ($left -gt 0.5) { "$(Format-Dur $e)  $([char]0x00B7)  $(Format-Dur $left) left" } else { Format-Dur $e }
                $st.Time.Foreground = $Brush.Accent
                $U.RunStepTime.Text = $st.Time.Text
            }
            'pending' { $remain += $st.Est }
        }
    }
    $pct = if ($total -gt 0) { [Math]::Min(100, 100 * $doneW / $total) } else { 0 }
    if ($S.RunState -eq 'done') { $pct = 100 }
    $U.RunOverallBar.Value = $pct
    $U.RunOverallPct.Text = '{0:n0}%' -f $pct
    $info = "Elapsed $(Format-Dur $elapsed)"
    if ($S.RunState -eq 'running') { $info += "   $([char]0x00B7)   about $(Format-Dur $remain) left" }
    $nDone = @($S.Steps | Where-Object { $_.State -in 'done', 'skip' }).Count
    $info += "   $([char]0x00B7)   $nDone of $($S.Steps.Count) steps"
    $U.RunOverallInfo.Text = $info
    if ($cur) {
        $U.RunStepTitle.Text = $cur.Title
        if ($cur.Pct -ge 0) { $U.RunStepBar.IsIndeterminate = $false; $U.RunStepBar.Value = $cur.Pct } else { $U.RunStepBar.IsIndeterminate = $true }
        $U.RunStepInfo.Text = if ($cur.Msg) { $cur.Msg } else { $S.LastLine }
    }
}
function Get-Kv([string]$line) {
    $h = @{}
    foreach ($m in [regex]::Matches($line, '(\w+)=(?:"([^"]*)"|(\S+))')) {
        $h[$m.Groups[1].Value] = if ($m.Groups[2].Success) { $m.Groups[2].Value } else { $m.Groups[3].Value }
    }
    $h
}
function Receive-Line([string]$raw) {
    $isErr = $raw.StartsWith('E')
    $line = $raw.Substring(1)
    if ($line -eq "`0EOF") { $S.Run.Eof++; return }
    if (-not $isErr -and $line.StartsWith('##VS ')) {
        $kv = Get-Kv $line
        if ($line -match '^##VS plan ') {
            if ($kv.n -eq '1') { Clear-Steps }
            Add-Step $kv.step $kv.title ([double]$kv.est)
        } elseif ($line -match '^##VS progress ') {
            $st = Get-Step $kv.step
            if ($st) { $st.Pct = [double]$kv.pct; if ($kv.msg) { $st.Msg = $kv.msg } }
        } elseif ($line -match '^##VS check ') {
            Write-Log ("  [{0}] {1}: {2}" -f $kv.state, $kv.name, $kv.msg)
        } elseif ($line -match '^##VS run ') {
            $S.Run.Final = $kv.state; $S.Run.FinalMsg = $kv.msg
        } elseif ($kv.step) {
            $st = Get-Step $kv.step
            if (-not $st) { Add-Step $kv.step $kv.step 10; $st = Get-Step $kv.step }
            switch ($kv.state) {
                'start' { $S.LastLine = ''; Set-StepState $st 'running'; Write-Log ''; Write-Log "== $($st.Title)" }
                'done'  { $st.Pct = 100; Set-StepState $st 'done' $kv.msg ([double]$kv.secs); Write-Log "   done: $($st.Title) ($(Format-Dur ([double]$kv.secs)))" }
                'skip'  { Set-StepState $st 'skip' $kv.msg ([double]$kv.secs); Write-Log "   skipped: $($st.Title) ($($kv.msg))" }
                'fail'  { Set-StepState $st 'fail' $kv.msg ([double]$kv.secs); $S.FailedStep = $st.Id; Write-Log "   FAILED: $($st.Title): $($kv.msg)" }
            }
        }
        return
    }
    Write-Log $(if ($isErr) { "! $line" } else { $line })
    $t = $line.Trim()
    if ($t) { $S.LastLine = $t }
}
function Start-SetupRun([string]$from = '') {
    $exe = (Get-Process -Id $PID).Path
    $q = { param($s) if ($s -match '[\s"]') { '"' + ($s -replace '"', '\"') + '"' } else { $s } }
    if ($Demo) {
        $argv = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $Repo 'tools\setup-demo.ps1'), '-Protocol', '-Mode', $S.Mode, '-Speed', $(if ($Screenshot) { '2' } else { '1' }))
        if ($DemoFailAt -and -not $from) { $argv += @('-FailAt', $DemoFailAt) }
    } elseif ($S.Mode -eq 'Player') {
        $argv = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $Repo 'setup.ps1'), '-Protocol', '-Mode', 'Player', '-Install')
        if ($Config) { $argv += @('-Config', $ConfigPath) }
        if ($U.PlSkate.IsChecked) { $argv += '-SkateData' }
        if ($U.PlWorld.IsChecked) { $argv += '-WorldData' }
        if ($U.PlForce.IsChecked) { $argv += '-Force' }
        $argv += @('-Stance', $(if ($U.PlGoofy.IsChecked) { 'Goofy' } else { 'Regular' }))
        if ($U.PlRestart.IsChecked) { $argv += @('-ForceClose', '-Restart') }
    } else {
        $argv = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $Repo 'setup.ps1'), '-Protocol', '-Mode', 'Dev')
        if ($Config) { $argv += @('-Config', $ConfigPath) }
        if ($U.OptSkateData.IsChecked) { $argv += '-SkateData' }
        if (-not $U.OptGenerate.IsChecked) { $argv += '-SkipGenerate' }
        if ($U.OptGenerate.IsChecked -and $U.OptForce.IsChecked) { $argv += '-Force' }
        if ($U.OptGenerate.IsChecked -and $U.OptWorldData.IsChecked) { $argv += '-WorldData' }
        if (-not $U.OptBuild.IsChecked) { $argv += '-SkipBuild' }
        if ($U.OptInstall.IsChecked) { $argv += '-Install'; if ($U.OptRestart.IsChecked) { $argv += @('-ForceClose', '-Restart') } }
    }
    if ($from) { $argv += @('-From', $from) }
    $psi = New-Object Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = (@($argv | ForEach-Object { & $q $_ }) -join ' ')
    $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true; $psi.WorkingDirectory = $Repo
    $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true; $psi.RedirectStandardInput = $true
    $psi.EnvironmentVariables['VISE_SKATE_PROTOCOL'] = '1'

    # log file (build\ is ignored by git)
    $logDir = Join-Path $Repo 'build\setup-logs'
    New-Item -ItemType Directory -Force $logDir | Out-Null
    $S.LogFile = Join-Path $logDir ("{0}-{1}.log" -f $(if ($Demo) { 'demo' } else { 'setup' }), (Get-Date -Format 'yyyyMMdd-HHmmss'))
    if ($S.LogWriter) { $S.LogWriter.Dispose() }
    $S.LogWriter = New-Object IO.StreamWriter($S.LogFile, $false, (New-Object Text.UTF8Encoding $false))
    $S.LogWriter.AutoFlush = $true
    $U.LogPath.Text = $S.LogFile
    Write-Log "# $exe $($psi.Arguments)"
    Write-Log "# started $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') in $Repo"

    $p = [Diagnostics.Process]::Start($psi)
    $p.StandardInput.Close()
    $reader = { param($stream, $queue, $tag) while ($true) { $l = $stream.ReadLine(); if ($null -eq $l) { break }; $queue.Enqueue($tag + $l) }; $queue.Enqueue($tag + "`0EOF") }
    $readers = @()
    foreach ($pair in @(@($p.StandardOutput, 'O'), @($p.StandardError, 'E'))) {
        $ps = [powershell]::Create()
        [void]$ps.AddScript($reader.ToString()).AddArgument($pair[0]).AddArgument($S.Queue).AddArgument($pair[1])
        $readers += [pscustomobject]@{ Ps = $ps; Handle = $ps.BeginInvoke() }
    }
    $S.Run = @{ Proc = $p; Readers = $readers; T0 = Get-Date; Eof = 0; Final = ''; FinalMsg = ''; From = $from }
    $S.RunState = 'running'; $S.Cancelled = $false; $S.FailedStep = ''; $S.LastFrom = $from
    $U.RunTitle.Text = if ($from) { "Retrying from '$from'" } else { 'Setting up' }
    $U.RunOverallBar.Foreground = $Win.FindResource('AccentGrad')
    $U.RunStepBar.IsIndeterminate = $true
    $U.RunStepTitle.Text = 'Starting ...'; $U.RunStepInfo.Text = ''; $U.RunStepTime.Text = ''
    Update-Footer
}
function Stop-SetupRun {
    if (-not $S.Run -or $S.RunState -ne 'running') { return }
    $S.Cancelled = $true
    Write-Log '# cancel: stopping the process tree'
    try {
        $k = New-Object Diagnostics.ProcessStartInfo 'taskkill.exe', "/PID $($S.Run.Proc.Id) /T /F"
        $k.CreateNoWindow = $true; $k.UseShellExecute = $false
        ([Diagnostics.Process]::Start($k)).WaitForExit(10000) | Out-Null
    } catch { }
    try { if (-not $S.Run.Proc.HasExited) { $S.Run.Proc.Kill() } } catch { }
}
function Complete-SetupRun {
    $p = $S.Run.Proc
    $code = try { $p.ExitCode } catch { -1 }
    foreach ($r in $S.Run.Readers) { try { $r.Ps.EndInvoke($r.Handle) | Out-Null } catch { }; $r.Ps.Dispose() }
    $cur = Get-RunningStep
    if ($S.Cancelled) {
        if ($cur) { Set-StepState $cur 'cancel' 'cancelled by you'; $S.FailedStep = $cur.Id }
        $S.RunState = 'cancelled'
    } elseif ($code -eq 0 -and $S.Run.Final -eq 'done') { $S.RunState = 'done' }
    else {
        if ($cur) { Set-StepState $cur 'fail' "exit code $code"; $S.FailedStep = $cur.Id }
        $S.RunState = 'failed'
        if (-not $S.Run.FinalMsg) { $S.Run.FinalMsg = "setup ended with exit code $code" }
    }
    Write-Log "# finished: $($S.RunState) (exit $code) $(Get-Date -Format 'HH:mm:ss')"
    $U.RunStepBar.IsIndeterminate = $false
    switch ($S.RunState) {
        'done' { $U.RunTitle.Text = 'Done'; $U.RunOverallBar.Foreground = $Win.FindResource('OkGrad'); $U.RunStepTitle.Text = 'All steps finished'; $U.RunStepBar.Value = 100; $U.RunStepInfo.Text = ''; $U.RunStepTime.Text = '' }
        'failed' { $U.RunTitle.Text = 'Stopped: a step failed'; $U.RunStepInfo.Text = $S.Run.FinalMsg; $U.LogPane.Visibility = 'Visible'; $U.BtnLogToggle.Content = 'Hide live log' }
        'cancelled' { $U.RunTitle.Text = 'Cancelled'; $U.RunStepInfo.Text = 'The run was stopped; Retry continues from the cancelled step.' }
    }
    Update-RunTimes
    Update-Footer
    Build-DoneSummary
    if ($S.RunState -eq 'done' -and -not $S.Shots) {
        $t = New-Object Windows.Threading.DispatcherTimer
        $t.Interval = [TimeSpan]::FromMilliseconds(1200)
        $t.Add_Tick({ param($sender, $e) $sender.Stop(); if ($S.Page -eq 3 -and $S.RunState -eq 'done') { Show-Page 4 } })
        $t.Start()
    }
}

# ---- Done page ------------------------------------------------------------------------------------------------------
function Build-DoneSummary {
    $U.DoneTable.Children.Clear()
    foreach ($st in $S.Steps) {
        $x = @"
<Border $XmlNs Padding="10,6" Margin="0,0,0,1" CornerRadius="6">
  <Grid>
    <Grid.ColumnDefinitions><ColumnDefinition Width="32"/><ColumnDefinition Width="300"/><ColumnDefinition Width="90"/><ColumnDefinition Width="*"/></Grid.ColumnDefinitions>
    <Grid x:Name="Icon" Width="20" Height="20" HorizontalAlignment="Left"/>
    <TextBlock x:Name="T" Grid.Column="1" VerticalAlignment="Center"/>
    <TextBlock x:Name="D" Grid.Column="2" VerticalAlignment="Center" Foreground="#8C93A8" FontFamily="Cascadia Mono, Consolas" FontSize="12"/>
    <TextBlock x:Name="M" Grid.Column="3" VerticalAlignment="Center" Foreground="#8C93A8" FontSize="12" TextTrimming="CharacterEllipsis"/>
  </Grid>
</Border>
"@
        $b = [Windows.Markup.XamlReader]::Parse($x)
        Set-Icon $b.FindName('Icon') $(if ($st.State -eq 'running') { 'pending' } else { $st.State })
        $b.FindName('T').Text = $st.Title
        $b.FindName('D').Text = switch ($st.State) { 'done' { Format-Dur $st.Secs } 'skip' { 'skipped' } 'fail' { 'failed' } 'cancel' { 'cancelled' } default { 'not run' } }
        $b.FindName('M').Text = $st.Sub.Text
        if ($st.Sub.Visibility -ne 'Visible') { $b.FindName('M').Text = '' }
        if ($st.State -eq 'fail') { $b.FindName('M').Foreground = $Brush.Fail }
        [void]$U.DoneTable.Children.Add($b)
    }
    $el = if ($S.Run) { Format-Dur ((Get-Date) - $S.Run.T0).TotalSeconds } else { '' }
    switch ($S.RunState) {
        'done' { Set-Icon $U.DoneIcon 'ok'; $U.DoneTitle.Text = $(if ($Demo) { 'Demo finished: time to skate' } else { 'All set: time to skate' })
                 $U.DoneSub.Text = $(if ($S.Mode -eq 'Player') { "Finished in $el. Start the game from larp; in game open VISE Menu > Skate, or hold LB for the skate card. Settings live in larp's bin\plugins\vise-skate.ini." }
                 elseif ($U.OptInstall.IsChecked -and -not $Demo) { "Finished in $el. Installed: start the game, then VISE Menu > Skate (or hold LB for the skate card)." } else { "Finished in $el. Install with install.ps1 (or tick Install and run again), then in game: VISE Menu > Skate." }) }
        'failed' { Set-Icon $U.DoneIcon 'fail'; $U.DoneTitle.Text = 'Setup stopped'; $U.DoneSub.Text = "$($S.Run.FinalMsg). Retry from the Run page after fixing it; the log has the details." }
        'cancelled' { Set-Icon $U.DoneIcon 'cancel'; $U.DoneTitle.Text = 'Cancelled'; $U.DoneSub.Text = 'Nothing else runs. Retry continues from the cancelled step.' }
    }
}

# ---- navigation -----------------------------------------------------------------------------------------------------
function Update-Stepper {
    $U.Stepper.Children.Clear()
    $names = if ($S.Mode -eq 'Player') { @('Welcome', 'Your games', 'Downloads', 'Install', 'Done') } else { @('Welcome', 'Paths', 'Options', 'Downloads', 'Run', 'Done') }
    $pos = [Array]::IndexOf($S.Seq, $S.Page)
    for ($i = 0; $i -lt $names.Count; $i++) {
        $on = $i -eq $pos; $past = $i -lt $pos
        $circleFill = if ($on) { '{DynamicResource AccentGrad}' } elseif ($past) { '#2BC48A' } else { '#232836' }
        $numFg = if ($on -or $past) { '#14100C' } else { '#8C93A8' }
        $txtFg = if ($on) { '#FFFFFF' } elseif ($past) { '#C9CEDB' } else { '#6B7389' }
        $num = if ($past) { '&#x2713;' } else { "$($i + 1)" }
        $sep = if ($i -lt $names.Count - 1) { '<Border Width="44" Height="2" CornerRadius="1" Background="#262C3A" Margin="14,0,14,0" VerticalAlignment="Center"/>' } else { '' }
        $x = "<StackPanel $XmlNs Orientation=`"Horizontal`"><Border Width=`"24`" Height=`"24`" CornerRadius=`"12`" Background=`"$circleFill`"><TextBlock Text=`"$num`" FontSize=`"12`" FontWeight=`"Bold`" Foreground=`"$numFg`" HorizontalAlignment=`"Center`" VerticalAlignment=`"Center`"/></Border><TextBlock Text=`"$($names[$i])`" Margin=`"9,0,0,0`" VerticalAlignment=`"Center`" FontWeight=`"$(if ($on) { 'SemiBold' } else { 'Normal' })`" Foreground=`"$txtFg`"/>$sep</StackPanel>"
        [void]$U.Stepper.Children.Add([Windows.Markup.XamlReader]::Parse($x))
    }
}
function Update-Footer {
    $p = $S.Page
    $player = $S.Mode -eq 'Player'
    $running = $S.RunState -eq 'running'
    $U.BtnBack.Visibility = if ($p -in 1, 2, 5) { 'Visible' } elseif ($p -eq 3 -and -not $running) { 'Visible' } else { 'Collapsed' }
    $U.BtnCancelRun.Visibility = if ($p -eq 3 -and $running) { 'Visible' } else { 'Collapsed' }
    $U.BtnRetry.Visibility = if ($p -eq 3 -and $S.RunState -in 'failed', 'cancelled' -and $S.FailedStep) { 'Visible' } else { 'Collapsed' }
    $U.BtnNext.IsEnabled = $true
    $U.BtnNext.MinWidth = 120; $U.BtnNext.FontSize = 13
    switch ($p) {
        0 { $U.BtnNext.Content = "Let's go"; $U.FooterInfo.Text = "Configuration: $ConfigPath" }
        1 {
            if ($player) {
                $U.BtnNext.Content = 'Next'
                $U.BtnNext.IsEnabled = [bool]$S.CanStart -or $Demo
                $U.FooterInfo.Text = if ($S.StartProblem -and -not $Demo) { $S.StartProblem } else { "Ready: $($S.PlayerEstimate). Next saves your paths to setup.config.ps1." }
                $U.FooterInfo.Foreground = if ($S.StartProblem -and -not $S.CanStart -and -not $Demo) { $Brush.Fail } else { $Brush.Muted }
            } else {
                $U.BtnNext.Content = 'Next'; $U.FooterInfo.Foreground = $Brush.Muted
                $U.FooterInfo.Text = $(if ($Demo) { 'Demo mode: the configuration is not saved.' } else { 'Next saves these paths to setup.config.ps1.' })
            }
        }
        2 { $U.BtnNext.Content = 'Next'; $U.BtnNext.IsEnabled = [bool]$S.CanStart -or $Demo; $U.FooterInfo.Text = $S.ConfigSavedNote }
        5 {
            # Start / Install stays blocked until every needed download is verified
            $dl = Get-DlProblem
            $U.BtnNext.Content = if ($player) { $(if ($Demo) { 'Install (demo)' } else { 'Install' }) } else { $(if ($Demo) { 'Start demo run' } else { 'Start setup' }) }
            if ($player) { $U.BtnNext.MinWidth = 180; $U.BtnNext.FontSize = 15 }
            $U.BtnNext.IsEnabled = ([bool]$S.CanStart -and -not $dl) -or $Demo
            $why = if ($S.StartProblem) { $S.StartProblem } else { $dl }
            $U.FooterInfo.Text = if ($why -and -not $Demo) { $why } elseif ($player) { "Ready: $($S.PlayerEstimate)." } else { "Ready. $($S.ConfigSavedNote)" }
            $U.FooterInfo.Foreground = if ($why -and -not $Demo) { $Brush.Fail } else { $Brush.Muted }
        }
        3 {
            $U.BtnNext.Content = 'Summary'
            $U.BtnNext.IsEnabled = -not $running -and $S.RunState -ne 'idle'
            $U.FooterInfo.Text = if ($running) { 'Running: you can keep using your PC; Cancel stops the whole process tree.' } else { "Log: $($S.LogFile)" }
        }
        4 { $U.BtnNext.Content = 'Close'; $U.FooterInfo.Text = "Log: $($S.LogFile)" }
    }
    if ($p -notin 1, 5) { $U.FooterInfo.Foreground = $Brush.Muted }
}
function Show-Page([int]$i) {
    $S.Page = $i
    for ($k = 0; $k -lt $Pages.Count; $k++) { $Pages[$k].Visibility = if ($k -eq $i) { 'Visible' } else { 'Collapsed' } }
    Update-Stepper
    if ($i -eq 5) { Update-Downloads $true }
    if ($i -in 1, 2, 5) { Update-Options }
    Update-Footer
}
function Save-Paths {
    if ($Demo) { return $true }
    try {
        $vals = Get-Values; $h = @{}; foreach ($k in $vals.Keys) { $h[$k] = $vals[$k] }
        $h.Stance = if ($U.PlGoofy.IsChecked) { 'Goofy' } else { 'Regular' }
        $changed = -not (Test-Path -LiteralPath $ConfigPath)
        foreach ($k in $h.Keys) { if ("$($S.Loaded[$k])" -ne $h[$k]) { $changed = $true } }
        if ($changed) { Save-Config $h; foreach ($k in $h.Keys) { $S.Loaded[$k] = $h[$k] }; $S.ConfigSavedNote = "Saved $ConfigPath" }
        else { $S.ConfigSavedNote = "Unchanged: $ConfigPath" }
        return $true
    } catch { [Windows.MessageBox]::Show($Win, "Could not write ${ConfigPath}:`n$($_.Exception.Message)", 'vise-skate setup', 'OK', 'Error') | Out-Null; return $false }
}
function Start-Run { $S.LogBuffer.Clear() | Out-Null; $U.LogBox.Clear(); Clear-Steps; Show-Page 3; Start-SetupRun }
function Invoke-Next {
    switch ($S.Page) {
        0 { Show-Page 1 }
        1 { if (Save-Paths) { if ($S.Mode -eq 'Player') { Show-Page 5 } else { Show-Page 2 } } }
        2 { Show-Page 5 }
        5 { Start-Run }
        3 { Show-Page 4 }
        4 { $Win.Close() }
    }
}
function Invoke-Back {
    $pos = [Array]::IndexOf($S.Seq, $S.Page)
    if ($pos -gt 0) { Show-Page $S.Seq[$pos - 1] }
}

# ---- wiring ---------------------------------------------------------------------------------------------------------
$S.LogBuffer = New-Object Text.StringBuilder
$S.CanStart = $false
# Welcome: estimates table
$rowsW = @(@('Build (runtime + plugin)', '5-10 min', '~1 GB'), @('Generators', '5-10 min', '~0.3 GB'), @('Skate 3 data', '10-20 min', '~2 GB'), @('World data', '30-60 min', '~2 GB'))
for ($i = 0; $i -lt $rowsW.Count; $i++) {
    [void]$U.WelcomeTable.RowDefinitions.Add((New-Object Windows.Controls.RowDefinition))
}
foreach ($c in 0..2) { $cd = New-Object Windows.Controls.ColumnDefinition; if ($c -eq 0) { $cd.Width = '*' } else { $cd.Width = 'Auto' }; [void]$U.WelcomeTable.ColumnDefinitions.Add($cd) }
for ($i = 0; $i -lt $rowsW.Count; $i++) {
    for ($c = 0; $c -lt 3; $c++) {
        $t = New-Object Windows.Controls.TextBlock
        $t.Text = $rowsW[$i][$c]; $t.Margin = '0,3,14,3'; $t.Foreground = if ($c -eq 0) { $Brush.Text } else { $Brush.Muted }
        [Windows.Controls.Grid]::SetRow($t, $i); [Windows.Controls.Grid]::SetColumn($t, $c)
        [void]$U.WelcomeTable.Children.Add($t)
    }
}
$U.WelcomeConfig.Text = if (Test-Path -LiteralPath $ConfigPath) { "Your saved paths in $(Split-Path $ConfigPath -Leaf) are filled in for you." } else { 'No setup.config.ps1 yet: the next page fills in what it can find.' }

# Paths: rows from the configuration (or empty + auto-detect)
$raw = Read-RawConfig $ConfigPath
foreach ($k in $raw.Keys) { if (-not ($Settings | Where-Object { $_.Key -eq $k })) { $S.ExtraKeys[$k] = $raw[$k] } }
foreach ($def in $Settings) {
    Add-SettingRow $def
    $v = if ($raw.ContainsKey($def.Key)) { "$($raw[$def.Key])" } else { '' }
    $S.Loaded[$def.Key] = $v
    $S.Rows[$def.Key].Box.Text = $v
}
if (-not $raw.Count) { if (-not $S.Rows.Generator.Box.Text) { $S.Rows.Generator.Box.Text = 'Visual Studio 18 2026' } }

# Downloads: a card per downloads.json item; the info rows (cargo / rustup fetch them) under their own header
foreach ($it in @(Get-VsDownloads $Repo)) {
    if ($it.info -and -not $S.DlInfoHead) { Add-GroupHeader 'Fetched by cargo / rustup while building (for your information)' $U.DlCards; $S.DlInfoHead = $U.DlCards.Children[$U.DlCards.Children.Count - 1] }
    Add-DlCard $it
}

# Options defaults: Skate data when the disc is set and nothing is converted yet
$sdd = $S.Rows.SkateDataDir.Box.Text
$U.OptSkateData.IsChecked = [bool]$S.Rows.SkateDisc.Box.Text -and -not ($sdd -and (Test-Path -LiteralPath (Join-Path $sdd 'assets\private\stock\skater-collections.json')))
$U.OptGenerate.IsChecked = $true; $U.OptBuild.IsChecked = $true
foreach ($cb in @($U.OptSkateData, $U.OptGenerate, $U.OptForce, $U.OptWorldData, $U.OptBuild, $U.OptInstall, $U.OptRestart)) {
    $cb.Add_Click({ param($sender, $e)
        if ($sender -eq $U.OptSkateData) { foreach ($k in 'SkateDisc', 'SkateDataDir', 'SkatePython') { $S.Rows[$k].DirtyAt = (Get-Date).AddSeconds(-1) } }
        Update-Options })
}
# Player options: Skate data unless it is converted already and no disc is set; world data on (the accurate
# collision); stance from the configuration.
$U.PlSkate.IsChecked = -not ((-not $S.Rows.SkateDisc.Box.Text) -and $sdd -and (Test-Path -LiteralPath (Join-Path $sdd 'assets\private\stock\skater-collections.json')))
$U.PlWorld.IsChecked = $true
$U.PlGoofy.IsChecked = "$($raw.Stance)" -eq 'Goofy'
$S.Loaded.Stance = if ($raw.ContainsKey('Stance')) { "$($raw.Stance)" } else { '' }
foreach ($cb in @($U.PlSkate, $U.PlWorld, $U.PlForce, $U.PlGoofy, $U.PlRestart)) {
    $cb.Add_Click({ param($sender, $e)
        if ($sender -eq $U.PlSkate) { foreach ($k in 'SkateDisc', 'SkateDataDir', 'SkateDonorDir') { $S.Rows[$k].DirtyAt = (Get-Date).AddSeconds(-1) } }
        Update-Options })
}
$U.BtnAdvanced.Add_Click({
    if ($U.AdvPanel.Visibility -eq 'Visible') { $U.AdvPanel.Visibility = 'Collapsed'; $U.BtnAdvanced.Content = "Advanced $([char]0x25BE)" }
    else { $U.AdvPanel.Visibility = 'Visible'; $U.BtnAdvanced.Content = "Advanced $([char]0x25B4)" } })
$U.BtnModeSwitch.Add_Click({ Switch-Mode $(if ($S.Mode -eq 'Player') { 'Dev' } else { 'Player' }) })

$U.BtnNext.Add_Click({ Invoke-Next })
$U.BtnBack.Add_Click({ Invoke-Back })
$U.BtnCancelRun.Add_Click({ Stop-SetupRun })
$U.BtnRetry.Add_Click({ if ($S.FailedStep) { $from = $S.FailedStep; Start-SetupRun $from } })
$U.BtnLogToggle.Add_Click({
    if ($U.LogPane.Visibility -eq 'Visible') { $U.LogPane.Visibility = 'Collapsed'; $U.BtnLogToggle.Content = 'Show live log' }
    else { $U.LogPane.Visibility = 'Visible'; $U.BtnLogToggle.Content = 'Hide live log'; $U.LogBox.ScrollToEnd() } })
$U.BtnAutoAll.Add_Click({ foreach ($k in $Findable) { if (-not $S.Rows[$k].Box.Text.Trim()) { Start-Find $k $false } } })
$U.BtnRecheck.Add_Click({ foreach ($k in $S.Rows.Keys) { Start-Check $k } })
$U.BtnMin.Add_Click({ $Win.WindowState = 'Minimized' })
$U.BtnClose.Add_Click({ $Win.Close() })
$U.TitleBar.Add_MouseLeftButtonDown({ param($sender, $e) if ($e.ButtonState -eq 'Pressed') { try { $Win.DragMove() } catch { } } })
function Open-Path([string]$p) { if ($p -and (Test-Path -LiteralPath $p)) { Start-Process explorer.exe -ArgumentList "`"$p`"" } else { [Windows.MessageBox]::Show($Win, "Not there yet:`n$p", 'vise-skate setup') | Out-Null } }
$U.BtnOpenLog.Add_Click({ if ($S.LogFile -and (Test-Path $S.LogFile)) { Start-Process notepad.exe -ArgumentList "`"$($S.LogFile)`"" } })
$U.BtnOpenGenerated.Add_Click({ Open-Path (Get-GenDir) })
$U.BtnOpenBuild.Add_Click({ Open-Path (Join-Path $Repo 'build\Release') })
$U.BtnOpenSkateData.Add_Click({ Open-Path $S.Rows.SkateDataDir.Box.Text.Trim() })
$U.BtnOpenBin.Add_Click({ Open-Path $S.Rows.LarpBin.Box.Text.Trim() })
$U.BtnOpenRepo.Add_Click({ Open-Path $Repo })
$Win.Add_Closing({ param($sender, $e)
    if ($S.RunState -eq 'running' -and -not $S.Shots) {
        $a = [Windows.MessageBox]::Show($Win, 'Setup is still running. Stop it and close?', 'vise-skate setup', 'YesNo', 'Warning')
        if ("$a" -ne 'Yes') { $e.Cancel = $true; return }
        Stop-SetupRun
    }
})

# The UI pump: background check results, debounced checks, the child's output, timers. ~12 times a second.
$Timer = New-Object Windows.Threading.DispatcherTimer
$Timer.Interval = [TimeSpan]::FromMilliseconds(80)
$Timer.Add_Tick({
    try {
        Receive-Jobs
        Update-DlProgress
        if ($S.Run) {
            $n = 0; $line = $null
            while ($n -lt 3000 -and $S.Queue.TryDequeue([ref]$line)) { Receive-Line $line; $n++ }
            if ($S.LogBuffer.Length) {
                $U.LogBox.AppendText($S.LogBuffer.ToString()); $S.LogChars += $S.LogBuffer.Length; [void]$S.LogBuffer.Clear()
                if ($S.LogChars -gt 600000) { $t = $U.LogBox.Text; $U.LogBox.Text = $t.Substring($t.Length - 300000); $S.LogChars = 300000 }
                if ($U.LogPane.Visibility -eq 'Visible') { $U.LogBox.ScrollToEnd() }
            }
            if ($S.RunState -eq 'running') {
                Update-RunTimes
                if ($S.Run.Eof -ge 2 -and $S.Run.Proc.HasExited -and $S.Queue.IsEmpty) { Complete-SetupRun }
            }
        }
        if ($S.Shots) { Step-Screenshots }
    } catch { $S.LogBuffer.AppendLine("! wizard error: $($_.Exception.Message) $($_.InvocationInfo.PositionMessage)") | Out-Null }
})

# ---- -Screenshot: render pages to PNG ------------------------------------------------------------------------------
function Save-Shot([string]$name) {
    $Win.UpdateLayout()
    $scale = 1.5
    $w = [int]($Win.ActualWidth * $scale); $h = [int]($Win.ActualHeight * $scale)
    $rtb = New-Object Windows.Media.Imaging.RenderTargetBitmap($w, $h, (96 * $scale), (96 * $scale), [Windows.Media.PixelFormats]::Pbgra32)
    $rtb.Render($Win)
    $enc = New-Object Windows.Media.Imaging.PngBitmapEncoder
    $enc.Frames.Add([Windows.Media.Imaging.BitmapFrame]::Create($rtb))
    New-Item -ItemType Directory -Force $ScreenshotDir | Out-Null
    $path = Join-Path $ScreenshotDir "$name.png"
    $fs = [IO.File]::Create($path)
    try { $enc.Save($fs) } finally { $fs.Close() }
    [Console]::Out.WriteLine("screenshot: $path")
}
function Step-Screenshots {
    $sh = $S.Shots
    $t = ((Get-Date) - $sh.T0).TotalSeconds
    $pre = "$($S.Mode.ToLowerInvariant())-"
    $next = { param($stage) $sh.Stage = $stage; $sh.T0 = Get-Date }
    switch ($sh.Stage) {
        0 { if ($t -gt 1) { Save-Shot "${pre}1-welcome"; Show-Page 1; & $next 1 } }
        1 {
            $busy = $S.Pending.Count -gt 0 -or @($S.Rows.Values | Where-Object { $_.DirtyAt -or $_.State -in 'pending', 'checking' }).Count -gt 0
            if ((-not $busy -and $t -gt 1.5) -or $t -gt 40) {
                Save-Shot "${pre}2-paths"
                if ($S.Mode -eq 'Player') { $U.AdvPanel.Visibility = 'Visible'; $U.BtnAdvanced.Content = "Advanced $([char]0x25B4)"; $U.AdvPanel.BringIntoView(); & $next 10 }
                else { Show-Page 2; & $next 2 }
            }
        }
        10 { if ($t -gt 1) { Save-Shot "${pre}2b-advanced"; Invoke-Next; & $next 11 } }
        2 { if ($t -gt 1) { Save-Shot "${pre}3-options"; Invoke-Next; & $next 11 } }
        11 { if ($t -gt 3) { Save-Shot "${pre}3b-downloads"; Invoke-Next; $U.LogPane.Visibility = 'Visible'; $U.BtnLogToggle.Content = 'Hide live log'; & $next 3 } }
        3 { if ($t -gt 8) { Save-Shot "${pre}4-run"; & $next 4 } }
        4 { if ($S.RunState -ne 'running' -and $S.RunState -ne 'idle') { Show-Page 4; & $next 5 } elseif ($t -gt 120) { & $next 6 } }
        5 { if ($t -gt 1) { Save-Shot "${pre}5-done"; & $next 6 } }
        6 { $Timer.Stop(); $Win.Close() }
    }
}

# ---- go -------------------------------------------------------------------------------------------------------------
Start-Pool
$S.Mode = $Mode
$S.Seq = if ($Mode -eq 'Player') { @(0, 1, 5, 3, 4) } else { @(0, 1, 2, 5, 3, 4) }
Set-Layout
Update-Welcome
Show-Page 0
foreach ($k in $S.Rows.Keys) { Start-Check $k }
foreach ($k in $Findable) { if (-not $S.Rows[$k].Box.Text.Trim()) { Start-Find $k $false } }

if ($NoShow) {
    # a test: the window and every page are built (both modes); check the parts and quit without showing anything
    $deadline = (Get-Date).AddSeconds(60)
    while (($S.Pending.Count -or @($S.Rows.Values | Where-Object { $_.DirtyAt }).Count) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 100; Receive-Jobs }
    Receive-Jobs
    foreach ($i in 0..4) { Show-Page $i }
    Show-Page 5   # starts the download checks
    while ($S.Pending.Count -and (Get-Date) -lt $deadline.AddSeconds(60)) { Start-Sleep -Milliseconds 100; Receive-Jobs }
    Update-Footer
    $dlFooter = "$($U.FooterInfo.Text) | next: $($U.BtnNext.Content) enabled=$($U.BtnNext.IsEnabled)"
    Show-Page 1
    [Console]::Out.WriteLine("mode: $($S.Mode) (prebuilt binaries in bin\: $HavePrebuilt)")
    [Console]::Out.WriteLine("named controls: $($Names.Count) found")
    [Console]::Out.WriteLine("setting rows: $($S.Rows.Count); on the page: $($U.PathRows.Children.Count), under Advanced: $($U.AdvRows.Children.Count)")
    foreach ($r in $S.Rows.Values) { [Console]::Out.WriteLine(('  {0,-6} {1,-13} {2}' -f $r.State, $r.Key, $r.Status.Text)) }
    [Console]::Out.WriteLine("pip button: $($S.Rows['SkatePython'].Pip.Visibility)")
    [Console]::Out.WriteLine("player note: $($U.PlayerNote.Text)")
    [Console]::Out.WriteLine("start: can=$($S.CanStart) $($S.StartProblem) | footer: $($U.FooterInfo.Text) | next: $($U.BtnNext.Content)")
    [Console]::Out.WriteLine("options: $($U.OptSummary.Text) $($U.OptProblems.Text -replace "`n", ' ')")
    [Console]::Out.WriteLine("folder picker: $(if ($script:HavePicker) { 'IFileOpenDialog' } else { 'WinForms fallback' })")
    [Console]::Out.WriteLine("downloads page: needed = $((Get-NeededDownloads) -join ', ') | footer: $dlFooter")
    foreach ($c in $S.Dl.Values) { [Console]::Out.WriteLine(('  {0,-8} {1,-9} {2,-12} {3}' -f $c.State, $c.Root.Visibility, $c.Item.id, $c.Status.Text)) }
    $S.Pool.Close()
    return
}
if ($Screenshot) {
    $S.Shots = @{ Stage = 0; T0 = Get-Date }
    $Win.WindowStartupLocation = 'Manual'; $Win.Left = -20000; $Win.Top = -20000; $Win.ShowActivated = $false; $Win.ShowInTaskbar = $false
}
$Timer.Start()
[void]$Win.ShowDialog()
$Timer.Stop()
if ($S.RunState -eq 'running') { Stop-SetupRun }
if ($S.LogWriter) { $S.LogWriter.Dispose() }
try { $S.Pool.Close() } catch { }
