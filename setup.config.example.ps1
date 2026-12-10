# vise-skate setup configuration. Copy this file to setup.config.ps1 (ignored by git) and edit the paths.
# setup.ps1 reads it; every value can also come from an environment variable of the same name with a VISE_SKATE_
# prefix (e.g. $env:VISE_SKATE_GameDir), which wins over this file.
@{
    # Your own GTA VI Xbox Series 1.0.2.1 dump: the folder holding game_scarlett_master.exe and the .rpf archives.
    # Read only: nothing is ever written there.
    GameDir      = 'D:\GTA6\game'

    # vicerpf.exe (RPF9 tool, built with cargo: target\release\vicerpf.exe).
    Vicerpf      = 'D:\tools\vicerpf\target\release\vicerpf.exe'

    # Python 3.12 or newer (the real python.exe, not the Microsoft Store stub). Generators use the stdlib only.
    Python       = 'C:\Python312\python.exe'

    # CMake 3.24+ (the one in Visual Studio Build Tools works) and the Visual Studio generator to use.
    CMake        = 'cmake'
    Generator    = 'Visual Studio 18 2026'

    # Cargo (Rust; builds the offline rail census tool from SK8V's runtime crate).
    Cargo        = 'cargo'

    # VISE checkout: its sdk\include holds vise.h / vise_game.hpp.
    ViseDir      = 'D:\src\VISE'

    # SK8V checkout on the GTA VI port branch (the fork xdyujx/SK8V; see README):
    # host\include\skatev_runtime.h for the build, rust\skatev-runtime for the rail census tool, and
    # build\runtime\SkateVRuntime.dll (built there with tools\build-rust.ps1) for the install.
    Sk8vDir      = 'D:\src\SK8V'

    # SK8V's converted Skate 3 data (made by SK8V's own setup from your copy of Skate 3): the folder holding assets\
    # and audio\. install.ps1 writes it into the installed vise-skate.ini (data_root, audio_cache). Empty = the plugin
    # runs in layer mode (no Skate simulation, no sounds).
    SkateDataDir = 'D:\Skate 3\skate-data'

    # larp's bin folder (install target) and the launcher used by install.ps1 -Restart.
    LarpBin      = "$env:LOCALAPPDATA\CNF-Larp-Community\bin"
    Launcher     = "$env:LOCALAPPDATA\CNF-Larp-Community\series-s.cmd"

    # Optional: where install.ps1 keeps copies of replaced files and the last session's logs (empty = <repo>\backups).
    BackupDir    = ''

    # Optional: output folder of the generators (empty = <repo>\generated).
    GeneratedDir = ''
}
