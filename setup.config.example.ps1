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

    # Cargo (Rust via rustup; builds the runtime in runtime\ - its rust-toolchain.toml pins Rust 1.98.1, which rustup
    # installs on first use - the offline rail census tool and, with -SkateData, the skate-xma decoder).
    Cargo        = 'cargo'

    # VISE checkout: its sdk\include holds vise.h / vise_game.hpp.
    ViseDir      = 'D:\src\VISE'

    # Converted Skate 3 data: the folder holding assets\ and audio\. setup.ps1 -SkateData writes it from SkateDisc;
    # a folder you already converted with SK8V's own setup works as it is. install.ps1 writes it into the installed
    # vise-skate.ini (data_root, audio_cache). Empty = the plugin runs in layer mode (no Skate simulation, no sounds).
    SkateDataDir = 'D:\Skate 3\skate-data'

    # Only for setup.ps1 -SkateData:
    # your Skate 3 (Xbox 360) disc: the ISO, or a folder holding its extracted files (default.xex, data\...).
    SkateDisc    = 'D:\Skate 3\Skate3.iso'
    # A Python with numpy and Pillow (the donor conversion tools need them; empty = Python above):
    #   <python> -m pip install numpy==2.2.6 Pillow==11.3.0
    SkatePython  = ''
    # Optional: an existing skate-3-rust-engine checkout at cb79689 (empty = -SkateData unpacks the pinned source zip
    # from downloads\ into generated\work\upstream), and an existing skate-xma.exe (empty = built from SK8V's source
    # zip in downloads\, LGPL-2.1+). downloads\: the setup wizard's Downloads page, or setup.ps1 -Fetch.
    SkateDonorDir = ''
    SkateXma     = ''

    # Your VISE folder: the folder holding vise_core.dll and plugins\, where your runtime (larp, vodka, ...) loads
    # VISE. install.ps1 installs there (-VisePath <dir> overrides it for one run). The setup wizard finds it while the
    # game runs, or for a runtime with a known folder (tools\setup-checks.ps1 Get-VsKnownRuntimes); else browse to it.
    VisePath     = ''

    # Skate stance: 'Regular' (left foot forward) or 'Goofy'; install.ps1 writes it into the installed ini
    # (presentation_flags bit 3).
    Stance       = 'Regular'

    # Optional: where install.ps1 keeps copies of replaced files and the last session's logs (empty = <repo>\backups).
    BackupDir    = ''

    # Optional: output folder of the generators (empty = <repo>\generated).
    GeneratedDir = ''
}
