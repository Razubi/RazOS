from pathlib import Path
import os
import shlex
import subprocess
import sys
from SCons.Variables import *
from SCons.Environment import *
from SCons.Node import *
from SCons.Script import Decider, Exit, SetOption
from build_scripts.phony_targets import PhonyTargets
from build_scripts.utility import ParseSize, RemoveSuffix
from build_scripts.nasm_scanner import RegisterNasmScanner

RegisterNasmScanner()

# Faster incremental builds: also use timestamps (not just content hashes) to
# decide what changed, and cache the dependency graph between runs.
Decider('MD5-timestamp')
SetOption('implicit_cache', 1)

# Default to one job per CPU unless -j/--jobs was given explicitly.
if not any(a.startswith(('-j', '--jobs')) for a in sys.argv[1:]):
    SetOption('num_jobs', os.cpu_count() or 1)

#
# ***  Windows: delegate the whole build to WSL ***
#
# A native Windows build cannot work: the i686-elf cross toolchain and QEMU
# are Linux binaries, and SCons' default MSVC link tool rejects the .elf
# targets ("An executable should have exactly one target with the suffix:
# .exe"). So on win32 we rerun the build inside WSL through
# scripts/build_linux.sh (which rsyncs the tree to a Linux filesystem,
# builds there and copies build/ back) and propagate its exit status.
# Set RAZOS_NATIVE_BUILD=1 to opt out.

if sys.platform == 'win32' and not os.environ.get('RAZOS_NATIVE_BUILD'):
    def _pick_wsl_distro():
        explicit = os.environ.get('RAZOS_WSL_DISTRO')
        if explicit:
            return explicit
        try:
            raw = subprocess.run(['wsl', '-l', '-q'], capture_output=True,
                                 check=True).stdout
            names = [n.strip() for n in
                     raw.decode('utf-16-le', 'replace').splitlines() if n.strip()]
        except (OSError, subprocess.CalledProcessError):
            return None
        # docker-desktop has no build tools; skip it and prefer a distro
        # that actually has scons and rsync installed.
        names = [n for n in names if n.lower() != 'docker-desktop']
        for name in names:
            probe = subprocess.run(
                ['wsl', '-d', name, '--', 'bash', '-c',
                 'command -v scons >/dev/null && command -v rsync >/dev/null'],
                capture_output=True)
            if probe.returncode == 0:
                return name
        return names[0] if names else None

    _distro = _pick_wsl_distro()
    if _distro is None:
        print('error: no WSL distribution found. RazOS must be built with the')
        print('       Linux cross toolchain; install WSL and run:')
        print('           ./scripts/build_linux.sh <scons args>')
        Exit(1)

    _args = ' '.join(shlex.quote(a) for a in sys.argv[1:])
    _cmd = 'cd "$(wslpath -a %s)" && ./scripts/build_linux.sh %s' % (
        shlex.quote(str(Path('.').resolve())), _args)
    print('razos: delegating build to WSL (%s): build_linux.sh %s'
          % (_distro, _args))
    Exit(subprocess.run(['wsl', '-d', _distro, '--', 'bash', '-c', _cmd]).returncode)

VARS = Variables('build_scripts/config.py', ARGUMENTS)
VARS.AddVariables(
    EnumVariable("config",
                 help="Build configuration",
                 default="debug",
                 allowed_values=("debug", "release")),

    EnumVariable("arch", 
                 help="Target architecture", 
                 default="i686",
                 allowed_values=("i686",)),

    EnumVariable("imageType",
                 help="Type of image",
                 default="disk",
                 allowed_values=("floppy", "disk")),

    EnumVariable("imageFS",
                 help="Filesystem used on the disk image",
                 default="fat32",
                 allowed_values=("fat12", "fat16", "fat32", "ext2")),

    EnumVariable("mountMethod",
                 help="How files are copied into the disk image",
                 default="mountless",
                 allowed_values=("mountless", "guestfs", "mount"))
    )
VARS.Add("imageSize", 
         help="The size of the image, will be rounded up to the nearest multiple of 512. " +
              "You can use suffixes (k/m/g). " +
              "For floppies, the size is fixed to 1.44MB.",
         default="250m",
         converter=ParseSize)
VARS.Add("toolchain", 
         help="Path to toolchain directory.",
         default="../.toolchains")
VARS.Add(BoolVariable("warnings",
                      help="Enable compiler warnings (-Wall -Wextra)",
                      default=False))

#
# ***  Host environment ***
#

_env = dict(os.environ)
_tmp = str(Path('.').resolve() / '.wsltmp')
os.makedirs(_tmp, exist_ok=True)
_env['TMPDIR'] = _tmp
_env['TMP'] = _tmp
_env['TEMP'] = _tmp

HOST_ENVIRONMENT = Environment(variables=VARS,
    ENV = _env,
    AS = 'nasm',
    CFLAGS = ['-std=c99'],
    CXXFLAGS = ['-std=c++17'],
    CCFLAGS = ['-g', '-pipe'],
    STRIP = 'strip',
)

HOST_ENVIRONMENT.Append(
    PROJECTDIR = HOST_ENVIRONMENT.Dir('.').srcnode()
)

if HOST_ENVIRONMENT['config'] == 'debug':
    HOST_ENVIRONMENT.Append(CCFLAGS = ['-O0'])
else:
    HOST_ENVIRONMENT.Append(CCFLAGS = ['-O3'])

if HOST_ENVIRONMENT['warnings']:
    HOST_ENVIRONMENT.Append(CCFLAGS = ['-Wall', '-Wextra'])

if HOST_ENVIRONMENT['imageType'] == 'floppy':
    HOST_ENVIRONMENT['imageFS'] = 'fat12'

HOST_ENVIRONMENT.Replace(ASCOMSTR        = "Assembling [$SOURCE]",
                         CCCOMSTR        = "Compiling  [$SOURCE]",
                         CXXCOMSTR       = "Compiling  [$SOURCE]",
                         FORTRANPPCOMSTR = "Compiling  [$SOURCE]",
                         FORTRANCOMSTR   = "Compiling  [$SOURCE]",
                         SHCCCOMSTR      = "Compiling  [$SOURCE]",
                         SHCXXCOMSTR     = "Compiling  [$SOURCE]",
                         LINKCOMSTR      = "Linking    [$TARGET]",
                         SHLINKCOMSTR    = "Linking    [$TARGET]",
                         INSTALLSTR      = "Installing [$TARGET]",
                         ARCOMSTR        = "Archiving  [$TARGET]",
                         RANLIBCOMSTR    = "Ranlib     [$TARGET]")


#
# ***  Target environment ***
#

platform_prefix = ''
if HOST_ENVIRONMENT['arch'] == 'i686':
    platform_prefix = 'i686-elf-'

toolchainDir = Path(HOST_ENVIRONMENT['toolchain'], RemoveSuffix(platform_prefix, '-')).resolve()
toolchainBin = Path(toolchainDir, 'bin')

def FindGccLibs(compiler):
    # Ask the compiler where its libraries are (crtbegin.o, crtend.o, libgcc.a). The directory name
    # contains the GCC version, which could be anything: setup_toolchain.sh can build any version,
    # and the toolchain could be an older one that was built separately.
    try:
        result = subprocess.run([compiler, '-print-libgcc-file-name'], capture_output=True, text=True, check=True)
        return Path(result.stdout.strip()).parent
    except (OSError, subprocess.CalledProcessError):
        # the toolchain isn't built yet
        return Path(toolchainDir, 'lib', 'gcc', RemoveSuffix(platform_prefix, '-'))

toolchainGccLibs = FindGccLibs(Path(toolchainBin, f'{platform_prefix}gcc'))

TARGET_ENVIRONMENT = HOST_ENVIRONMENT.Clone(
    AR = f'{platform_prefix}ar',
    CC = f'{platform_prefix}gcc',
    CXX = f'{platform_prefix}g++',
    LD = f'{platform_prefix}g++',
    RANLIB = f'{platform_prefix}ranlib',
    STRIP = f'{platform_prefix}strip',
    OBJCOPY = f'{platform_prefix}objcopy',

    # toolchain
    TOOLCHAIN_PREFIX = str(toolchainDir),
    TOOLCHAIN_LIBGCC = str(toolchainGccLibs),
)


TARGET_ENVIRONMENT.Append(
    ASFLAGS = [
        '-f', 'elf',
        '-g'
    ],
    CCFLAGS = [
        '-ffreestanding',
        '-nostdlib'
    ],
    CXXFLAGS = [
        '-fno-exceptions',
        '-fno-rtti',
    ],
    LINKFLAGS = [
        '-nostdlib'
    ],
    LIBS = ['gcc'],
    LIBPATH = [ str(toolchainGccLibs) ],
)

TARGET_ENVIRONMENT['ENV']['PATH'] += os.pathsep + str(toolchainBin)

Help(VARS.GenerateHelpText(HOST_ENVIRONMENT))
Export('HOST_ENVIRONMENT')
Export('TARGET_ENVIRONMENT')

variantDir = 'build/{0}_{1}'.format(TARGET_ENVIRONMENT['arch'], TARGET_ENVIRONMENT['config'])
variantDirStage1 = variantDir + '/stage1_{0}'.format(TARGET_ENVIRONMENT['imageFS'])

SConscript('src/libs/core/SConscript', variant_dir=variantDir + '/libs/core', duplicate=0)

# Basic userland: syscall wrappers (libuser) and demo programs.
SConscript('src/userland/SConscript', variant_dir=variantDir + '/userland', duplicate=0)

SConscript('src/bootloader/mbr/SConscript', variant_dir=variantDir + '/mbr', duplicate=0)
SConscript('src/bootloader/stage1/SConscript', variant_dir=variantDirStage1, duplicate=0)
SConscript('src/bootloader/stage2/SConscript', variant_dir=variantDir + '/stage2', duplicate=0)
SConscript('src/kernel/SConscript', variant_dir=variantDir + '/kernel', duplicate=0)
SConscript('image/SConscript', variant_dir=variantDir, duplicate=0)

Import('image')
Default(image)

# Phony targets
PhonyTargets(HOST_ENVIRONMENT, 
             run=['./scripts/run.sh', HOST_ENVIRONMENT['imageType'], image[0].path],
             debug=['./scripts/debug.sh', HOST_ENVIRONMENT['imageType'], image[0].path],
             bochs=['./scripts/bochs.sh', HOST_ENVIRONMENT['imageType'], image[0].path],
             toolchain=['./scripts/setup_toolchain.sh', HOST_ENVIRONMENT['toolchain']],
             test=['./scripts/smoke_test.sh', image[0].path])

Depends('run', image)
Depends('debug', image)
Depends('bochs', image)
Depends('test', image)

Help("""
Targets:
  (default)  Build the bootable disk image
  run        Build and run in QEMU
  debug      Build and run paused with a GDB stub
  bochs      Build and run in Bochs
  test       Build and run the shell smoke test
  toolchain  Build the i686-elf cross toolchain
  -c         Clean generated outputs

Examples:
  scons -j8                      build with 8 jobs (default: one per CPU)
  scons config=release           optimized build
  scons imageType=floppy         bootable 1.44 MB floppy image
  scons warnings=1               enable -Wall -Wextra
""")
