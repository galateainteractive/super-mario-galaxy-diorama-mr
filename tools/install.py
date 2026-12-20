#!/usr/bin/env python3
"""Desktop installer. Includes Python, DolphinTool, the APK and adb.

Run from source: python tools/install.py (APK in out/Super-Mario-Galaxy-Diorama-MR.apk).
Build: python tools/build_installer.py --apk out/Super-Mario-Galaxy-Diorama-MR.apk --dolphin-tool PATH
"""
import multiprocessing

# Must run before importing Tk or parsing arguments: frozen conversion workers
# re-enter this executable with multiprocessing's private command-line flags.
if __name__ == '__main__':
    multiprocessing.freeze_support()

import argparse
import concurrent.futures
import contextlib
import datetime
import os
from pathlib import Path
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import traceback
import webbrowser

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / 'cook'))
sys.path.insert(0, str(HERE))
import cook
import push_data

DEVELOPER_HELP = 'https://developers.meta.com/horizon/documentation/android-apps/enable-developer-mode/'
GIB = 1024 ** 3
DISC_EXTENSIONS = {'.iso', '.rvz', '.wbfs', '.gcz', '.wia', '.ciso'}
PRODUCT_NAME = 'Super Mario Galaxy Diorama MR'
INSTALLER_NAME = PRODUCT_NAME + ' Installer'
APK_NAME = 'Super-Mario-Galaxy-Diorama-MR.apk'
WORKSPACE_FOLDER = 'Super Mario Galaxy Diorama MR Install'
THEME = {
    'background': '#080c18',
    'card': '#12192b',
    'border': '#303b58',
    'text': '#eef1fa',
    'muted': '#9da9c6',
    'purple': '#855ff6',
    'purple_bright': '#ac8bff',
    'orange': '#f6974f',
    'green': '#4ccc90',
    'input': '#1c243a',
    'log': '#0b101d',
}


class InstallError(Exception):
    pass


def assets_dir():
    return Path(getattr(sys, '_MEIPASS', HERE.parent / 'out')) / 'assets'


def cache_dir():
    if sys.platform == 'win32':
        base = Path(os.environ.get('LOCALAPPDATA', Path.home() / 'AppData' / 'Local'))
    elif sys.platform == 'darwin':
        base = Path.home() / 'Library' / 'Caches'
    else:
        base = Path(os.environ.get('XDG_CACHE_HOME', Path.home() / '.cache'))
    return base / 'Super-Mario-Galaxy-Diorama-MR'


def find_adb():
    name = 'adb.exe' if sys.platform == 'win32' else 'adb'
    beside = Path(sys.executable).parent if getattr(sys, 'frozen', False) else HERE.parent
    for candidate in (assets_dir() / 'platform-tools' / name,
                      beside / 'platform-tools' / name):
        if candidate.is_file():
            return str(candidate)
    try:
        return push_data.find_adb()
    except SystemExit:
        raise InstallError(('Connection tools are missing. Use a packaged %s, '
                            'or put the Android platform-tools folder next to this launcher.') % INSTALLER_NAME) from None


def find_apk():
    bundled = assets_dir() / APK_NAME
    beside = Path(sys.executable).parent if getattr(sys, 'frozen', False) else HERE.parent / 'out'
    for candidate in (bundled, beside / APK_NAME):
        if candidate.is_file():
            return candidate
    raise InstallError('%s is missing. Use a packaged installer, '
                       'or put it in the out folder when running from source.' % APK_NAME)


def find_dolphin_tool():
    names = ('DolphinTool.exe',) if sys.platform == 'win32' else ('dolphin-tool', 'DolphinTool')
    beside = Path(sys.executable).parent if getattr(sys, 'frozen', False) else HERE.parent
    for directory in (assets_dir() / 'dolphin', beside / 'dolphin'):
        for name in names:
            candidate = directory / name
            if candidate.is_file():
                return str(candidate)
    for name in names:
        found = shutil.which(name)
        if found:
            return found
    raise InstallError(('The disc extraction tool is missing. Use the complete %s '
                        'with DolphinTool included, or select an already extracted game folder.') % INSTALLER_NAME)


def game_copy(path):
    source = Path(path).expanduser().resolve()
    if source.is_dir():
        return game_partition(source), False
    if source.is_file() and source.suffix.lower() in DISC_EXTENSIONS:
        return source, True
    raise InstallError('Choose your Super Mario Galaxy ISO, RVZ or WBFS file, '
                       'or an already extracted game folder.')


def dolphin_command(tool, *args, cwd=None):
    # Collected DolphinTool libraries need the frozen application's search path.
    # An external/source-mode tool uses the original system environment.
    bundled = getattr(sys, 'frozen', False) and Path(sys._MEIPASS) in Path(tool).resolve().parents
    env = os.environ.copy() if bundled else push_data.adb_environment()
    try:
        result = subprocess.run([tool] + list(args), cwd=cwd, env=env,
                                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, errors='replace',
                                creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    except OSError as error:
        raise InstallError('Could not start the disc extractor: ' + str(error)) from error
    if result.returncode:
        raise InstallError('Dolphin could not extract this game copy. Check that the file is complete '
                           'and readable.\n' + result.stdout.strip()[-4000:])
    return result.stdout


def extract_disc(image, destination):
    destination = Path(destination)
    if destination.exists():
        raise InstallError('Disc extraction requires a new temporary folder.')
    tool = find_dolphin_tool()
    print('Extracting %s with %s' % (image, tool), flush=True)
    output = dolphin_command(tool, 'extract', '-i', str(image), '-o', str(destination),
                             '--gameonly', '--quiet', cwd=str(destination.parent))
    if output.strip():
        print(output.strip(), flush=True)
    # Dolphin may return success after an incomplete extraction; validate the
    # game partition before handing it to the converter.
    return game_partition(destination)


@contextlib.contextmanager
def temporary_workspace(source, movies, working_directory=None):
    """Choose a writable disk with enough space, then clean only our own folder."""
    source = Path(source).resolve()
    required = (16 if movies else 8) * GIB if source.is_file() else (10 if movies else 4) * GIB
    candidates = ((Path(working_directory),) if working_directory else
                  (cache_dir(), source.parent, Path(tempfile.gettempdir())))
    attempted = set()
    failures = []
    scratch = None
    created_parent = None
    for candidate in candidates:
        base = candidate.expanduser().resolve()
        if base in attempted:
            continue
        attempted.add(base)
        if source.is_dir() and (base == source or source in base.parents):
            failures.append('%s: inside the extracted game folder' % base)
            continue
        try:
            base.mkdir(parents=True, exist_ok=True)
            available = shutil.disk_usage(base).free
            print('Working location: %s | Free: %.1f GB | Required: %.1f GB' %
                  (base, available / GIB, required / GIB), flush=True)
            if available < required:
                failures.append('%s\nFree: %.1f GB | Required: %.1f GB | Missing: %.1f GB' %
                                (base, available / GIB, required / GIB, (required - available) / GIB))
                continue
            workspace_base = base
            if working_directory:
                workspace_base = base / WORKSPACE_FOLDER
                try:
                    workspace_base.mkdir()
                    created_parent = workspace_base
                except FileExistsError:
                    if not workspace_base.is_dir() or workspace_base.resolve() != workspace_base:
                        raise InstallError('Choose a location where the installer can create its working folder.')
            scratch = tempfile.TemporaryDirectory(prefix='.smg-diorama-mr-install-', dir=workspace_base)
            break
        except OSError as error:
            print('Temporary storage unavailable at %s: %s' % (base, error), flush=True)
            failures.append('%s: %s' % (base, error))
    try:
        if scratch is None:
            if working_directory:
                message = 'Cannot use the selected working folder.'
            else:
                message = 'No temporary installation location has enough space or is writable.'
            hint = 'Choose a location with enough free space.'
            if movies:
                hint += ' You can also uncheck Include opening and ending movies to reduce the space required.'
            raise InstallError(message + '\n\n' + '\n\n'.join(failures) + '\n\n' + hint)
        with scratch as folder:
            print('Temporary working folder: ' + folder, flush=True)
            yield Path(folder)
    finally:
        if created_parent:
            # Only remove the named parent if this run created it and it is empty.
            with contextlib.suppress(OSError):
                created_parent.rmdir()


def run_adb(adb, *args, serial=None):
    command = [adb] + (['-s', serial] if serial else []) + list(args)
    # Redirect all streams: windowed frozen apps have no standard handles.
    result = subprocess.run(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, errors='replace',
                            env=push_data.adb_environment(),
                            creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    if result.returncode:
        raise InstallError(result.stdout.strip() or 'The headset connection command failed.')
    return result.stdout.strip()


def list_devices(adb):
    devices = []
    for line in run_adb(adb, 'devices', '-l').splitlines():
        words = line.split()
        if len(words) >= 2 and not line.startswith(('List ', '*')):
            devices.append((words[0], words[1], ' '.join(words[2:])))
    return devices


def choose_device(devices, selected=''):
    ready = [serial for serial, state, _ in devices if state == 'device']
    if selected and selected in ready:
        return selected
    if selected:
        raise InstallError('The selected headset is no longer connected. Reconnect it and click Refresh.')
    if len(ready) == 1:
        return ready[0]
    if len(ready) > 1:
        raise InstallError('Several devices are connected. Select your headset in the list.')
    if any(state == 'unauthorized' for _, state, _ in devices):
        raise InstallError('Put on the headset and accept Allow USB debugging, '
                           'then click Refresh. You can select Always allow from this computer.')
    if any(state == 'offline' for _, state, _ in devices):
        raise InstallError('The headset is offline. Reconnect the USB cable, wake the headset and click Refresh.')
    raise InstallError('No headset found. Enable developer mode, connect a USB data cable, '
                       'and accept USB debugging in the headset. On Linux, also check your USB device permissions.')


def game_partition(folder):
    root = Path(folder).expanduser().resolve()
    for candidate in (root, root / 'DATA'):
        if ((candidate / 'sys' / 'fst.bin').is_file()
                and (candidate / 'sys' / 'main.dol').is_file()
                and (candidate / 'files' / 'ObjectData').is_dir()
                and (candidate / 'files' / 'StageData').is_dir()):
            return candidate
    raise InstallError('Select the whole extracted disc folder, or its DATA folder. '
                       'It must contain sys/main.dol, sys/fst.bin and the game files. '
                       'In Dolphin, use Extract Entire Disc.')


def free_device_bytes(adb, serial):
    output = run_adb(adb, 'shell', 'df -k /sdcard', serial=serial)
    for line in reversed(output.splitlines()):
        fields = line.split()
        if len(fields) >= 4 and fields[1].isdigit() and fields[3].isdigit():
            return int(fields[3]) * 1024
    raise InstallError('Could not check the headset storage. Reconnect it and try again.\n' + output)


# Makers and brands of the headsets known to run the app (ro.product.manufacturer
# and ro.product.brand, compared without case, spaces, '-' and '_').
KNOWN_HEADSET_VENDORS = {'oculus', 'meta', 'playfordream', 'yvr'}


def vendor_key(name):
    return ''.join(c for c in name.lower() if c not in ' -_')


def is_known_headset(manufacturer, brand, model):
    """Meta Quest headsets and the Play For Dream MR (model PFDM MR, brand YVR)."""
    return (vendor_key(manufacturer) in KNOWN_HEADSET_VENDORS or vendor_key(brand) in KNOWN_HEADSET_VENDORS
            or model.upper().startswith('PFDM'))


def checked_headset(adb, selected, confirm):
    serial = choose_device(list_devices(adb), selected)
    # Prevent accidentally installing to an Android phone listed by adb.
    manufacturer = run_adb(adb, 'shell', 'getprop ro.product.manufacturer', serial=serial)
    brand = run_adb(adb, 'shell', 'getprop ro.product.brand', serial=serial)
    model = run_adb(adb, 'shell', 'getprop ro.product.model', serial=serial)
    print('Headset: %s (manufacturer %s, brand %s, serial %s)' % (model, manufacturer, brand, serial), flush=True)
    if not is_known_headset(manufacturer, brand, model):
        device = '%s (%s)' % (model or 'unknown model', manufacturer or 'unknown maker')
        if confirm is None or not confirm(
                'The selected device is %s, which is not a headset %s is known to run on.\n\n'
                'Install to it anyway? Choose No if this is a phone or a tablet.' % (device, PRODUCT_NAME)):
            raise InstallError('The selected device is %s, not a known headset. '
                               'Disconnect other Android devices and select your headset.' % device)
        print('Installing to an unknown device, as confirmed.', flush=True)
    return serial


def update_game(selected, status, confirm=None):
    """Update the bundled APK using the same package and existing game directory."""
    adb = find_adb()
    apk = find_apk()
    status('Checking existing installation...', 5)
    serial = checked_headset(adb, selected, confirm)
    # Android's pm may return a nonzero exit status when a package is absent.
    installed = run_adb(adb, 'shell', 'pm path ' + push_data.PACKAGE + ' || true', serial=serial)
    if not any(line.startswith('package:') for line in installed.splitlines()):
        raise InstallError('Diorama MR is not installed. Choose your disc and use Install first.')
    # Match the converted game checks in the app's setup screen.
    command = (
        'cd ' + push_data.DEST + ' 2>/dev/null && '
        'test -s sys/fst.bin && test -s sys/ErrorMessageArchive.arc && '
        'test -s sys/StoryEvent.bcsv && test -s sys/GalaxyID.bcsv && '
        'test "$(head -c 4 files/ObjectData/Coin.arc 2>/dev/null)" = CRAR && '
        'for lang in UsEnglish UsFrench UsSpanish EuEnglish EuFrench EuGerman EuSpanish EuItalian JpJapanese KrKorean; do '
        'if test -s "files/$lang/MessageData/Message.arc"; then echo READY; break; fi; done'
    )
    try:
        data = run_adb(adb, 'shell', command, serial=serial)
    except InstallError as error:
        raise InstallError('Could not verify the existing game data. Check that the headset is connected '
                           'and has a converted game in the installer folder. ' + str(error)) from error
    if data != 'READY':
        raise InstallError('Compatible converted game files were not found. Use Install with your disc to repair the game data.')
    status('Installing the application update...', 50)
    print(run_adb(adb, 'install', '--no-incremental', '-r', str(apk), serial=serial), flush=True)
    status('Updated! Your game files, saves and settings are preserved.', 100)


def install_game(game, selected, movies, status, confirm=None, working_directory=None):
    """All heavy work runs off the UI thread; errors stop before copying bad data."""
    source, is_image = game_copy(game)
    if is_image:
        find_dolphin_tool()  # Fail early, before doing any heavy work.
    adb = find_adb()
    apk = find_apk()
    status('Checking headset and storage...', 2)
    serial = checked_headset(adb, selected, confirm)
    if free_device_bytes(adb, serial) < (7 if movies else 3) * GIB:
        raise InstallError('Free at least %d GB on the headset and try again.' % (7 if movies else 3))
    with temporary_workspace(source, movies, working_directory) as scratch:
        cooked = scratch / 'cooked'
        if is_image:
            status('Extracting your disc with Dolphin...', 5)
            source = extract_disc(source, scratch / 'extracted')
        status('Converting your game...', 20)

        def progress(done, total):
            status('Converting game files: %d / %d' % (done, total),
                   20 + 45 * done / max(total, 1))

        result = cook.convert(str(source), str(cooked), with_movies=movies,
                              jobs=min(os.cpu_count() or 1, 8), progress=progress)
        if result:
            raise InstallError('Some game files could not be converted. '
                               'See the log for the filenames; extract the whole disc again and retry.')
        size = sum(path.stat().st_size for path in cooked.rglob('*') if path.is_file())
        if free_device_bytes(adb, serial) < size * 2 + apk.stat().st_size + 512 * 1024 ** 2:
            raise InstallError('The headset needs more free storage to copy and unpack this game '
                               '(about %.1f GB). Free space and retry.' % ((size * 2 + 512 * 1024 ** 2) / GIB))
        available = shutil.disk_usage(scratch).free
        required = size + 512 * 1024 ** 2
        if available < required:
            raise InstallError('Not enough space to pack the converted game in:\n%s\n'
                               'Free: %.1f GB | Required: %.1f GB | Missing: %.1f GB' %
                               (scratch, available / GIB, required / GIB, (required - available) / GIB))
        status('Installing %s...' % PRODUCT_NAME, 67)
        print(run_adb(adb, 'install', '--no-incremental', '-r', str(apk), serial=serial), flush=True)

        def copying(message):
            if message.startswith('packing'):
                status('Preparing game files for copying...', 72)
            elif message.startswith('copying'):
                status('Copying the game to your headset...', 80)
            else:
                status('Finishing installation on your headset...', 95)

        push_data.copy_data(str(cooked), adb=adb, serial=serial,
                            progress=copying, temp_dir=str(scratch))
    status('Installed! Open %s on your headset (Quest: Library > Unknown Sources).' % PRODUCT_NAME, 100)


def self_test():
    """Exercise imports and frozen multiprocessing without a headset or game."""
    import tkinter
    tkinter.Tcl()  # Verify bundled Tcl without opening a window/display.
    with tempfile.TemporaryDirectory() as scratch:
        src = Path(scratch) / 'input.txt'
        dst = Path(scratch) / 'output.txt'
        src.write_text(INSTALLER_NAME + ' worker test', encoding='utf-8')
        with concurrent.futures.ProcessPoolExecutor(max_workers=2,
                mp_context=multiprocessing.get_context('spawn')) as pool:
            stats, notes, error = pool.submit(cook.process, (str(src), str(dst), 'copy')).result(timeout=60)
        assert error is None and stats['copied'] == 1 and dst.read_bytes() == src.read_bytes()
    if getattr(sys, 'frozen', False):
        assert find_apk().is_file()
        assert Path(find_adb()).is_file()
        assert '--gameonly' in dolphin_command(find_dolphin_tool(), 'extract', '--help')


class Installer:
    def __init__(self, root, allow_unknown=False):
        import tkinter as tk
        from tkinter import filedialog, messagebox, ttk
        self.tk, self.ttk = tk, ttk
        self.filedialog, self.messagebox = filedialog, messagebox
        self.root, self.events = root, queue.Queue()
        self.busy = False
        self.allow_unknown = allow_unknown
        root.title(INSTALLER_NAME)
        root.geometry('900x840')
        root.minsize(820, 780)
        root.configure(background=THEME['background'])
        root.protocol('WM_DELETE_WINDOW', self.close)

        style = ttk.Style(root)
        try:
            style.theme_use('clam')
        except tk.TclError:
            pass
        style.configure('Root.TFrame', background=THEME['background'])
        style.configure('Card.TFrame', background=THEME['card'], bordercolor=THEME['border'],
                        darkcolor=THEME['border'], lightcolor=THEME['border'], borderwidth=1, relief='solid')
        style.configure('Card.TLabel', background=THEME['card'], foreground=THEME['text'], font=('Segoe UI', 9))
        style.configure('Muted.TLabel', background=THEME['card'], foreground=THEME['muted'], font=('Segoe UI', 9))
        style.configure('Step.TLabel', background=THEME['card'], foreground=THEME['purple_bright'],
                        font=('Segoe UI', 10, 'bold'))
        style.configure('Footer.TLabel', background=THEME['background'], foreground=THEME['muted'], font=('Segoe UI', 9))
        style.configure('TEntry', fieldbackground=THEME['input'], foreground=THEME['text'],
                        insertcolor=THEME['text'], bordercolor=THEME['border'], padding=7)
        style.configure('TCombobox', fieldbackground=THEME['input'], background=THEME['input'],
                        foreground=THEME['text'], arrowcolor=THEME['text'], bordercolor=THEME['border'], padding=6)
        style.map('TCombobox', fieldbackground=[('readonly', THEME['input'])],
                  foreground=[('readonly', THEME['text'])])
        style.configure('Secondary.TButton', background=THEME['input'], foreground=THEME['text'],
                        bordercolor=THEME['border'], focusthickness=0, padding=(13, 8), font=('Segoe UI', 9, 'bold'))
        style.map('Secondary.TButton', background=[('active', THEME['border']), ('disabled', THEME['card'])],
                  foreground=[('disabled', THEME['muted'])])
        style.configure('Primary.TButton', background=THEME['purple'], foreground='white',
                        borderwidth=0, focusthickness=0, padding=(18, 13), font=('Segoe UI', 11, 'bold'))
        style.map('Primary.TButton', background=[('active', THEME['purple_bright']), ('disabled', THEME['border'])],
                  foreground=[('disabled', THEME['muted'])])
        style.configure('Card.TCheckbutton', background=THEME['card'], foreground=THEME['text'],
                        indicatorcolor=THEME['input'], bordercolor=THEME['border'], font=('Segoe UI', 9))
        style.map('Card.TCheckbutton', background=[('active', THEME['card'])],
                  indicatorcolor=[('selected', THEME['purple'])])
        style.configure('Galatea.Horizontal.TProgressbar', troughcolor='#1d253c', background=THEME['purple'],
                        bordercolor='#1d253c', lightcolor=THEME['purple'], darkcolor=THEME['orange'], thickness=10)

        self.header = tk.Canvas(root, height=134, highlightthickness=0, borderwidth=0,
                                background='#181f3f')
        self.header.pack(fill='x')
        self.header.bind('<Configure>', self.draw_header)

        panel = ttk.Frame(root, style='Root.TFrame', padding=(28, 24, 28, 12))
        panel.pack(fill='both', expand=True)
        panel.columnconfigure(0, weight=1)
        panel.rowconfigure(5, weight=1)

        game_card = ttk.Frame(panel, style='Card.TFrame', padding=16)
        game_card.grid(row=0, column=0, sticky='ew')
        game_card.columnconfigure(0, weight=1)
        ttk.Label(game_card, text='01   YOUR SUPER MARIO GALAXY COPY', style='Step.TLabel').grid(
            row=0, column=0, columnspan=2, sticky='w', pady=(0, 11))
        self.folder = tk.StringVar()
        self.folder_entry = ttk.Entry(game_card, textvariable=self.folder)
        self.folder_entry.grid(row=1, column=0, sticky='ew')
        self.browse = ttk.Button(game_card, text='CHOOSE DISC...', style='Secondary.TButton', command=self.pick_game)
        self.browse.grid(row=1, column=1, padx=(10, 0))
        self.movies = tk.BooleanVar(value=True)
        self.folder_button = ttk.Button(game_card, text='USE EXTRACTED FOLDER...', style='Secondary.TButton', command=self.pick_folder)
        self.folder_button.grid(row=2, column=0, sticky='w', pady=(10, 0))
        self.movies_check = ttk.Checkbutton(game_card, text='Include opening and ending movies',
                                             style='Card.TCheckbutton', variable=self.movies)
        self.movies_check.grid(row=2, column=1, sticky='e', padx=(10, 0), pady=(10, 0))
        ttk.Label(game_card, text='Uses your legally obtained ISO, RVZ, WBFS, NKit ISO, or extracted disc folder.',
                  style='Muted.TLabel').grid(row=3, column=0, columnspan=2, sticky='w', pady=(10, 0))
        ttk.Label(game_card, text='Temporary installation location (optional)', style='Card.TLabel').grid(
            row=4, column=0, columnspan=2, sticky='w', pady=(14, 4))
        self.working_directory = tk.StringVar()
        self.working_entry = ttk.Entry(game_card, textvariable=self.working_directory)
        self.working_entry.grid(row=5, column=0, sticky='ew')
        self.working_button = ttk.Button(game_card, text='CHOOSE LOCATION...', style='Secondary.TButton',
                                         command=self.pick_workspace)
        self.working_button.grid(row=5, column=1, padx=(10, 0))
        ttk.Label(game_card, text='Creates the Super Mario Galaxy Diorama MR Install folder automatically. Leave empty for auto.',
                  style='Muted.TLabel').grid(row=6, column=0, columnspan=2, sticky='w', pady=(6, 0))

        quest_card = ttk.Frame(panel, style='Card.TFrame', padding=16)
        quest_card.grid(row=1, column=0, sticky='ew', pady=(14, 0))
        quest_card.columnconfigure(0, weight=1)
        ttk.Label(quest_card, text='02   META QUEST OVER USB', style='Step.TLabel').grid(
            row=0, column=0, columnspan=2, sticky='w', pady=(0, 11))
        self.device = tk.StringVar()
        self.devices = ttk.Combobox(quest_card, textvariable=self.device, state='readonly')
        self.devices.grid(row=1, column=0, sticky='ew')
        self.refresh_button = ttk.Button(quest_card, text='REFRESH', style='Secondary.TButton', command=self.refresh)
        self.refresh_button.grid(row=1, column=1, padx=(10, 0))
        help_button = ttk.Button(quest_card, text='DEVELOPER MODE HELP', style='Secondary.TButton',
                                 command=lambda: webbrowser.open(DEVELOPER_HELP))
        help_button.grid(row=2, column=0, sticky='w', pady=(10, 0))
        ttk.Label(quest_card, text='Connect the Quest and allow USB debugging inside the headset.',
                  style='Muted.TLabel').grid(row=2, column=1, sticky='e', padx=(10, 0), pady=(10, 0))

        actions = ttk.Frame(panel, style='Root.TFrame')
        actions.grid(row=2, column=0, sticky='ew', pady=(14, 0))
        actions.columnconfigure(0, weight=1)
        actions.columnconfigure(1, weight=1)
        self.install_button = ttk.Button(actions, text='INSTALL GAME',
                                         style='Primary.TButton', command=self.start)
        self.install_button.grid(row=0, column=0, sticky='ew', padx=(0, 6))
        self.update_button = ttk.Button(actions, text='UPDATE EXISTING INSTALLATION',
                                        style='Secondary.TButton', command=lambda: self.start(update=True))
        self.update_button.grid(row=0, column=1, sticky='ew', padx=(6, 0))
        self.status = tk.StringVar(value='Install with your game copy, or update an existing installation without choosing a disc.')
        ttk.Label(panel, textvariable=self.status, style='Footer.TLabel', wraplength=840).grid(
            row=3, column=0, sticky='w', pady=(10, 0))
        self.bar = ttk.Progressbar(panel, maximum=100, style='Galatea.Horizontal.TProgressbar')
        self.bar.grid(row=4, column=0, sticky='ew', pady=(8, 10))
        self.log = tk.Text(panel, height=5, state='disabled', wrap='word', background=THEME['log'],
                           foreground='#dbe2ef', insertbackground=THEME['text'], selectbackground=THEME['purple'],
                           relief='solid', borderwidth=1, highlightthickness=1, highlightbackground=THEME['border'],
                           font=('Consolas', 8))
        self.log.grid(row=5, column=0, sticky='nsew')
        ttk.Label(panel, text='GALATEA DIORAMA MODS  |  The installer never contains commercial game data.',
                  style='Footer.TLabel').grid(row=6, column=0, sticky='w', pady=(10, 0))
        self.root.after(100, self.drain)
        self.root.after(200, self.refresh)

    def draw_header(self, event=None):
        canvas = self.header
        width = max(1, canvas.winfo_width())
        height = max(1, canvas.winfo_height())
        canvas.delete('all')
        left = (24, 31, 63)
        right = (55, 27, 82)
        step = 4
        for x in range(0, width, step):
            t = x / max(1, width - 1)
            color = '#%02x%02x%02x' % tuple(round(left[i] + (right[i] - left[i]) * t) for i in range(3))
            canvas.create_rectangle(x, 0, x + step, height, fill=color, outline=color)
        canvas.create_oval(width - 245, -155, width + 115, 205, fill='#392553', outline='')
        canvas.create_line(0, height - 2, width, height - 2, fill=THEME['orange'], width=3)
        canvas.create_text(29, 22, anchor='nw', text='GALATEA DIORAMA MODS', fill=THEME['orange'],
                           font=('Segoe UI', 13, 'bold'))
        canvas.create_text(25, 52, anchor='nw', text=PRODUCT_NAME, fill='white',
                           font=('Segoe UI', 27, 'bold'))
        canvas.create_text(29, 105, anchor='nw', text='Your galaxy, placed as a living mixed-reality tabletop.',
                           fill=THEME['muted'], font=('Segoe UI', 9))

    def pick_game(self):
        path = self.filedialog.askopenfilename(title='Choose your Super Mario Galaxy copy',
            filetypes=[('Game disc images', '*.iso *.rvz *.wbfs *.gcz *.wia *.ciso'), ('All files', '*')])
        if path:
            self.folder.set(path)

    def pick_folder(self):
        path = self.filedialog.askdirectory(title='Choose the extracted game folder', mustexist=True)
        if path:
            self.folder.set(path)

    def pick_workspace(self):
        path = self.filedialog.askdirectory(title='Choose a drive or parent folder for ' + WORKSPACE_FOLDER,
                                            mustexist=True)
        if path:
            self.working_directory.set(path)

    def controls(self, enabled):
        state = 'normal' if enabled else 'disabled'
        for widget in (self.folder_entry, self.browse, self.movies_check, self.refresh_button,
                       self.folder_button, self.working_entry, self.working_button,
                       self.install_button, self.update_button):
            widget.configure(state=state)
        self.devices.configure(state='readonly' if enabled else 'disabled')

    def refresh(self):
        self.refresh_button.configure(state='disabled')

        def detect():
            try:
                devices = list_devices(find_adb())
                self.events.put(('devices', devices))
            except Exception as error:
                self.events.put(('detect-error', str(error)))
        threading.Thread(target=detect, daemon=True).start()

    def start(self, update=False):
        if not update and not self.folder.get().strip():
            self.messagebox.showinfo('Choose your game', 'Click Browse and select your game copy.')
            return
        args = (self.folder.get(), self.device.get(), self.movies.get(), update, self.working_directory.get().strip())
        self.busy = True
        self.controls(False)
        self.bar.configure(mode='determinate', value=0)
        self.log.configure(state='normal')
        self.log.delete('1.0', 'end')
        self.log.configure(state='disabled')
        threading.Thread(target=self.worker, args=args, daemon=True).start()

    def worker(self, folder, selected, movies, update=False, working_directory=None):
        log_path = None
        try:
            # Logs survive cleanup and can be attached to bug reports.
            logs = cache_dir() / 'logs'
            logs.mkdir(parents=True, exist_ok=True)
            stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S-%f')
            log_path = logs / ('install-%s.log' % stamp)
            with log_path.open('w', encoding='utf-8', buffering=1) as stream:
                with contextlib.redirect_stdout(stream), contextlib.redirect_stderr(stream):
                    print('%s\nPython: %s\nGame: %s\nMovies: %s\nWorking directory: %s' %
                          (INSTALLER_NAME, sys.version, folder, movies, working_directory or 'Automatic'), flush=True)
                    try:
                        status = lambda text, percent: self.events.put(('progress', text, percent))
                        if update:
                            update_game(selected, status, confirm=self.confirm)
                        else:
                            install_game(folder, selected, movies, status, confirm=self.confirm,
                                         working_directory=working_directory)
                    except BaseException:
                        traceback.print_exc()
                        raise
            self.events.put(('success', str(log_path)))
        except BaseException as error:
            detail = str(error)
            if isinstance(error, subprocess.CalledProcessError):
                detail = error.output or detail
            self.events.put(('error', detail, str(log_path) if log_path else 'Could not create a log.'))

    def confirm(self, question):
        """Called on the worker thread: the dialog is shown by the UI thread (drain)."""
        if self.allow_unknown:
            return True
        answer = {'done': threading.Event(), 'yes': False}
        self.events.put(('confirm', question, answer))
        answer['done'].wait()
        return answer['yes']

    def drain(self):
        try:
            while True:
                event = self.events.get_nowait()
                kind = event[0]
                if kind == 'confirm':
                    try:
                        event[2]['yes'] = bool(self.messagebox.askyesno('Unknown device', event[1], default='no'))
                    finally:
                        event[2]['done'].set()
                elif kind == 'progress':
                    self.status.set(event[1])
                    self.bar.stop()
                    self.bar.configure(mode='determinate', value=event[2])
                    if event[1].startswith(('Extracting', 'Preparing', 'Copying', 'Finishing', 'Installing')):
                        self.bar.configure(mode='indeterminate')
                        self.bar.start(20)
                elif kind == 'devices':
                    if self.busy:
                        continue
                    ready = [serial for serial, state, _ in event[1] if state == 'device']
                    self.devices.configure(values=ready)
                    if self.device.get() not in ready:
                        self.device.set(ready[0] if len(ready) == 1 else '')
                    try:
                        choose_device(event[1], self.device.get())
                        self.status.set('Headset connected. Choose Install Game or Update Existing Installation.')
                    except InstallError as error:
                        self.status.set(str(error))
                    if not self.busy:
                        self.refresh_button.configure(state='normal')
                elif kind == 'detect-error':
                    if self.busy:
                        continue
                    self.status.set(event[1])
                    if not self.busy:
                        self.refresh_button.configure(state='normal')
                elif kind in ('success', 'error'):
                    self.busy = False
                    self.controls(True)
                    self.bar.stop()
                    self.bar.configure(mode='determinate', value=100 if kind == 'success' else 0)
                    log_path = event[1] if kind == 'success' else event[2]
                    self.log.configure(state='normal')
                    if Path(log_path).is_file():
                        self.log.insert('end', Path(log_path).read_text(encoding='utf-8')[-16000:])
                    self.log.insert('end', '\nLog: ' + log_path)
                    self.log.see('end')
                    self.log.configure(state='disabled')
                    if kind == 'error':
                        self.status.set('Installation stopped. Fix the issue below and retry.')
                        self.messagebox.showerror('Installation stopped', event[1] + '\n\nLog: ' + log_path)
                    else:
                        self.messagebox.showinfo(PRODUCT_NAME + ' installed',
                            'Open %s on your headset (Quest: Library > Unknown Sources).\n\nLog: %s' % (PRODUCT_NAME, log_path))
        except queue.Empty:
            pass
        self.root.after(100, self.drain)

    def close(self):
        if self.busy:
            self.messagebox.showinfo('Installation running', 'Please wait for installation to finish before closing this window.')
            return
        self.root.destroy()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--self-test', action='store_true', help='test the packaged converter and worker processes')
    ap.add_argument('--self-test-report', type=Path, help='write the self-test result to a file (for windowed builds)')
    ap.add_argument('--convert-only', nargs=2, metavar=('GAME', 'OUTPUT'), help='extract and convert without connecting a headset')
    ap.add_argument('--without-movies', action='store_true')
    ap.add_argument('--allow-unknown-headset', action='store_true',
                    help='install to a device that is not a known headset without asking')
    args = ap.parse_args()
    if args.self_test:
        try:
            self_test()
            report, result = 'PASS: converter imports, Tcl, worker processes and bundled assets\n', 0
        except BaseException:
            report, result = traceback.format_exc(), 1
        if args.self_test_report:
            args.self_test_report.write_text(report, encoding='utf-8')
        elif sys.stdout is not None:
            print(report)
        return result
    if args.convert_only:
        # No console in Windows builds: write conversion details beside output.
        output = Path(args.convert_only[1]).resolve()
        if output.exists():
            ap.error('--convert-only requires a new output folder so existing files are preserved')
        output.parent.mkdir(parents=True, exist_ok=True)
        with output.with_name(output.name + '-conversion.log').open('w', encoding='utf-8', buffering=1) as log:
            with contextlib.redirect_stdout(log), contextlib.redirect_stderr(log):
                source, is_image = game_copy(args.convert_only[0])
                with temporary_workspace(source, not args.without_movies) as scratch:
                    if is_image:
                        source = extract_disc(source, scratch / 'extracted')
                    return cook.convert(str(source), str(output),
                                        jobs=min(os.cpu_count() or 1, 8), with_movies=not args.without_movies)
    import tkinter as tk
    root = tk.Tk()
    Installer(root, allow_unknown=args.allow_unknown_headset)
    root.mainloop()
    return 0


if __name__ == '__main__':
    sys.exit(main())
