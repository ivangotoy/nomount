# NoMount

> **WARNING:** This project operates directly at the kernel VFS layer and is intended for research and development. Proceed with caution.

**NoMount** is a VFS (Virtual File System) path redirection framework for Android kernels.

Unlike traditional mount solutions like Magic Mount or OverlayFS that rely on modifying the mount table and polluting `/proc/mounts`, NoMount operates purely in RAM. Instead of making a real mount, it intercepts path resolution and directory iteration dynamically, making file injections completely transparent to the Android system and userspace apps without generating any mounts.

<details>
<summary><strong>View Screenshots</strong></summary>
<br>
<table>
  <tr>
    <td width="50%" align="center"><a href="assets/module_home_status_driver_active.png"><img src="assets/module_home_status_driver_active.png" width="100%" alt="Home status (driver active)"></a></td>
    <td width="50%" align="center"><a href="assets/module_home_status_driver_unavailable.png"><img src="assets/module_home_status_driver_unavailable.png" width="100%" alt="Home status (driver unavailable)"></a></td>
  </tr>
  <tr>
    <td align="center"><sub><b>Home Status (Driver Active)</b></sub></td>
    <td align="center"><sub><b>Home Status (Driver Unavailable)</b></sub></td>
  </tr>
  <tr>
    <td width="50%" align="center"><a href="assets/module_list_modules_1.png"><img src="assets/module_list_modules_1.png" width="100%" alt="Modules list"></a></td>
    <td width="50%" align="center"><a href="assets/module_list_modules_2.png"><img src="assets/module_list_modules_2.png" width="100%" alt="Modules list showing external modules"></a></td>
  </tr>
  <tr>
    <td align="center"><sub><b>Modules List</b></sub></td>
    <td align="center"><sub><b>Modules list showing external modules</b></sub></td>
  </tr>
  <tr>
    <td width="50%" align="center"><a href="assets/module_exclusion_list_empty.png"><img src="assets/module_exclusion_list_empty.png" width="100%" alt="Exclusions list empty"></a></td>
    <td width="50%" align="center"><a href="assets/module_exclusion_list_notempty.png"><img src="assets/module_exclusion_list_notempty.png" width="100%" alt="Exclusions list with entries"></a></td>
  </tr>
  <tr>
    <td align="center"><sub><b>Exclusions (Empty)</b></sub></td>
    <td align="center"><sub><b>Exclusions (Active)</b></sub></td>
  </tr>
  <tr>
    <td width="50%" align="center"><a href="assets/module_apps_selector.png"><img src="assets/module_apps_selector.png" width="100%" alt="App selector"></a></td>
    <td width="50%" align="center"><a href="assets/module_custom_uid_dialog.png"><img src="assets/module_custom_uid_dialog.png" width="100%" alt="Manual UID entry dialog"></a></td>
  </tr>
  <tr>
    <td align="center"><sub><b>App Selector</b></sub></td>
    <td align="center"><sub><b>Manual UID Entry</b></sub></td>
  </tr>
  <tr>
    <td width="50%" align="center"><a href="assets/module_options_materialyou.png"><img src="assets/module_options_materialyou.png" width="100%" alt="Settings with Material You"></a></td>
    <td width="50%" align="center"><a href="assets/module_options_customcolor.png"><img src="assets/module_options_customcolor.png" width="100%" alt="Settings with custom color"></a></td>
  </tr>
  <tr>
    <td align="center"><sub><b>Settings (Material You)</b></sub></td>
    <td align="center"><sub><b>Settings (Custom Color)</b></sub></td>
  </tr>
  <tr>
    <td width="50%" align="center"><a href="assets/module_custom_color_presets.png"><img src="assets/module_custom_color_presets.png" width="100%" alt="Custom color presets"></a></td>
    <td width="50%" align="center"><a href="assets/module_custom_color_picker.png"><img src="assets/module_custom_color_picker.png" width="100%" alt="Custom color picker"></a></td>
  </tr>
  <tr>
    <td align="center"><sub><b>Custom Color Presets</b></sub></td>
    <td align="center"><sub><b>Custom Color Picker</b></sub></td>
  </tr>
</table>
</details>

## How it Works

When you set up a redirection, you provide two paths: the original file the system expects to find (e.g., `/vendor/etc/audio.conf`), and your modified file located elsewhere (e.g., `/data/local/tmp/mod.conf`).

Instead of applying global hooks in-kernel that affect the whole system, NoMount specifically modifies the directory operations of the target path directly in the RAM cache. When an application requests the original file, NoMount intercepts the call and creates a fake file representation in RAM. Once the application opens this file, NoMount internally opens your real modified file in the background and links them together. From that exact moment, any read, memory mapping (`mmap`), or data operation performed by the application is forwarded to your real file (except `mmap` when your real file lives on FUSE, tmpfs, overlayfs or incfs: it fails with `ENODEV`, while reads and writes still work; and a shared mapping is read-only: `PROT_WRITE` with `MAP_SHARED` fails with `EACCES`, as does a later `mprotect` to writable). The application reads the modified content naturally, completely unaware of the redirection.

NoMount also takes control of directory iteration. This allows you to inject entirely new files into existing system directories or completely hide existing ones (known as whiteouts). It also supports **opaque directories** (hiding everything in a directory except what you explicitly inject). When an app or a terminal command like `ls` tries to list the contents of a directory, NoMount dynamically injects the new entries or omits the hidden ones, reflecting the changes in file lists and system calls. 

Furthermore, NoMount includes a dedicated **UID filter**. Before any path interception occurs, NoMount checks the User ID (UID) of the application making the request. If the app's UID is flagged (such as a banking app or a root detector), NoMount simply steps aside and lets the kernel resolve the path normally. The isolated app will see the stock, untouched filesystem. This can be applied globally or scoped to specific UID ranges (e.g., Android's isolated processes).

This approach makes NoMount highly compatible with both read-only partitions (like `erofs`) and read-write partitions (like `ext4`), because the underlying partition is never modified. Furthermore, all communication between the userspace tool and the kernel is handled via the Linux keyring subsystem (`add_key`), completely bypassing the complications of traditional `/dev` nodes and IOCTL commands.

## How to Use It (Metamodule)

NoMount is distributed as a **Metamodule** for KernelSU (and forks) and APatch (and forks). This means it acts as a master module that dynamically intercepts and manages the mounting process of other standard modules in your system.

The NoMount module includes a built-in **WebUI** that allows you to easily control the kernel subsystem without touching the terminal:
* **Hot Load/Unload:** Enable or disable modules on the fly without rebooting.
* **App Exclusion (UID Isolation):** Select specific apps (like banking apps or anti-cheats) from a list. The WebUI extracts their UID and isolates them, ensuring they only see the stock, untouched filesystem. An excluded app can still read the injected files through an isolated process of its own (`android:isolatedProcess`) while the switch **Block Isolated UIDs** (`nm uid block_isolated`) is off; the switch acts on the isolated processes of all apps.
* **Global Flush:** Instantly clear all redirection rules.

### Do I need a custom kernel?

Since NoMount operates at the VFS layer, it requires kernel-level integration. However, how you get this integration depends on your device:

* **Standard GKI Kernels (5.10+):** You **DO NOT** need to modify your kernel. The NoMount release ZIP includes pre-compiled LKMs (Loadable Kernel Modules) that will inject the VFS subsystem automatically upon flashing. Once a rule was added, `rmmod nomount` is refused: the driver stays loaded until the next reboot.
* **Legacy Kernels (< 5.10) and Strict Kernels:** If you are on an older kernel (e.g., 4.14, 4.19) or a strictly locked kernel (e.g., Sultan kernels with `CONFIG_INTEGRATED_MODULES=y`), the pre-compiled LKMs will not load. You will need to integrate NoMount directly into your kernel source or compile a specific LKM for your device.

For detailed instructions on how to patch your kernel source or compile a custom LKM, please read [kernel/README.md](kernel/README.md). Its setup script takes the source from upstream (maxsteeel/nomount), without this fork's changes; for these, use `kernel/src` of this repository.

### How to Install the NoMount Metamodule

If your kernel already has NoMount integrated, or if you plan to use the included / compiled LKM, simply download the latest module of this fork from its [Releases](https://git.digtvbg.com/ivangotoy/nomount/releases). Flash it via KernelSU/APatch and reboot your device. These builds carry this fork's fixes on top of upstream, and KernelSU/APatch offers their updates from this fork's update feed.

Upstream's own builds are at its [Releases](https://github.com/maxsteeel/nomount/releases) and [Nightly builds (dev branch)](https://nightly.link/maxsteeel/nomount/workflows/build/dev); they do not have this fork's fixes and update from upstream's feed.

After rebooting, just install your favorite modules (like audio mods or system tweaks) in KernelSU/APatch exactly as you normally would. NoMount's Metamodule will automatically intercept them at boot and use VFS injection instead of traditional mounts.

### Safe Mode and Boot Status

When NoMount does not start on a boot, the reason is shown in its module description in KernelSU/APatch:
* **❌ Kernel not patched or module failed to load**: no NoMount driver answered on this boot (the kernel has none built in and the bundled LKM did not load). Only this boot is affected: the next boot tries again, for example after booting back into a kernel NoMount supports.
* **🚨 Bootloop Prevented**: the previous boot started NoMount but never completed. NoMount then turns on Safe Mode.

When NoMount starts but a module fails to inject, the boot goes on with the other modules and the description shows **⚠️ Injection completed with errors (see dmesg)**. The kernel log has a `nomount: failed loading module <id>` line for each module that failed. The next boot without errors puts the normal description back.

Safe Mode is the file `/data/adb/nomount/disable`, shown as the **Safe Mode** switch in the WebUI settings. While it exists, NoMount loads no driver and injects no modules on any boot. To leave it, turn the WebUI switch off, reinstall the module, or run `rm /data/adb/nomount/disable` in a root shell, then reboot. The switch also turns Safe Mode on by hand.

**Dump rules** in the WebUI settings writes every rule to the Android log (logcat) on each completed boot; **Dump rules now** does it once.

## How to Use It (CLI)

The subsystem is controlled via the `nm` binary. The CLI uses a simple command structure.

### Rule Commands
| Command | Description |
| --- | --- |
| `nm rule add <vpath> <rpath>` | Inject `rpath` file/directory at `vpath`. An `rpath` on the same filesystem as the place it is injected into is refused (`EXDEV`): a rename between the two would deadlock. A rule of any kind for a name that a tmpfs or ramfs (such as `/dev`, `/linkerconfig` or `/mnt`) already has is refused (`EOPNOTSUPP`, errno 95), because that name exists only in memory and would be gone until the reboot; a new name there works. A rule that injects at a name on sysfs or a cgroup file system is accepted, but using that name fails with the same error; names there can only be hidden. A rule takes the place of a file that another tool has bind-mounted at `vpath`: the mount is not seen any more. A new SELinux label of `rpath` (`chcon`, `restorecon`) after the first use shows at `vpath` only after a reboot. |
| `nm rule add --whiteout <vpath>` | Hide the file/directory at `vpath` (whiteout). |
| `nm rule add --opaque <vdir> <rdir>` | Hide the original contents of `vdir`: the folder shows only what is injected into it, not the files of `rdir`. A plain `nm rule add <vdir> <rdir>` shows the files of `rdir`; another rule for a path inside a subfolder that `rdir` has too is not supported. |
| `nm rule del [UID flags] <vpath>` | Remove the rule of `vpath` with exactly the given UID scope (`--uid`, `--uid-range`, `--uid-excluded` as in `add`, see below); without a UID flag, the rule for all UIDs. No fitting rule is no error: nothing is removed, exit code 0. |
| `nm rule list [--json] [--mod=<id\|path>]` | Show currently active injection rules (optionally filtered by module, whose whiteouts are then not listed: a whiteout names no module, and neither are files reached through a link that leads out of the module's folder; `json` without the dashes works too). One line per rule: a line break in a name is written as `\u000a`. |
| `nm rule clear` | Flush all rules immediately. |

> **Rules whose target is on a writable mount are root-only configuration.** Module rules target the read-only system partitions. A rule for a path on a writable mount (for example under `/data`) is supported, but only root should set one up, and only for files nothing else renames or links: on a writable mount, a `RENAME_EXCHANGE` started from a directory NoMount does not manage, or a hardlink into such a directory, hands the redirected file to the filesystem underneath, which then works on a file that is not its own. When an app that a rule leaves out (excluded, or outside the UIDs of the rule) can write in the folder and renames its own file from a folder without any rule onto the name with the rule, NoMount does not see that rename: every other app reads that file instead of the injected one, or sees a hidden name, until the kernel drops the entry from its cache. Such a rule also ties two filesystems together: a write through the redirected file waits while its backing filesystem is frozen, so on kernels that freeze filesystems for suspend, a write in flight can hang the suspend.

### UID Scoping (Advanced Rules)
You can restrict any rule to specific User IDs or ranges. This is useful for injecting files only for certain apps, or bypassing redirection for anti-cheat processes.
| Flag | Description |
| --- | --- |
| `--uid <id>` | Apply the rule only to a specific UID. UID 0 alone (`--uid 0`, `--uid-range 0-0`) is refused: the driver reads 0-0 as the global rule. |
| `--uid-range <a>-<b>` | Apply the rule to a range of UIDs. |
| `--uid-range all` | A scoped rule for UIDs 0-4294967295. It is not the default: a rule added without any UID flag is the global fallback, used only for UIDs that no scoped rule of the same path matches, while `--uid-range all` is a scoped rule and wins over that fallback. |
| `--uid-excluded <c>-<d>`| Leave the range out of the rule's `--uid` / `--uid-range` scope. The range must lie inside that scope and cannot start at 0, so "all UIDs except c-d" is `--uid-range all --uid-excluded <c>-<d>`. |

A folder can have rules for single UIDs and files of other rules in it, in any order: a UID the folder rule leaves out sees the stock folder with those files. A new folder that only holds files for one UID is seen by that UID alone. Not covered: when the folder rule covers UID 0 too (`--uid-range all --uid-excluded ...`) and the folder is on a tmpfs, an overlayfs or a partition mounted writable, or the file lies in something mounted below the folder, the excluded UIDs see the stock files without the injected ones.

*Note: You can combine these flags with `add` or `del` commands. Any other `--` word there is refused as an unknown option; a relative path that starts with `--` is written `./--name`.*

### UID Exceptions (Isolation)
Instead of scoping rules, you can globally isolate a UID so it sees the stock filesystem.
| Command | Description |
| --- | --- |
| `nm uid add <uid> [<uid> ...]` | Add app UIDs to the exception list (one request per UID). |
| `nm uid del <uid> [<uid> ...]` | Remove app UIDs from the exception list. |
| `nm uid list` | List all isolated UIDs. |
| `nm uid clear` | Clear all isolated UIDs. |
| `nm uid block_isolated on/off` | Toggle blocking for Android isolated processes (UIDs 90000-99999 of every Android user); `1` and `0` work too. |
| `nm uid block_isolated` | Print the blocking state: `1` (on) or `0` (off). |

An isolated app can still watch a stock folder with inotify, so opening, reading or closing an injected file or folder whose name has no stock entry there sends no inotify event to any app; what replaces a stock entry is reported as before. Not covered: on a partition or tmpfs mounted writable and in `/proc` new names are reported when they are opened, written, changed or deleted; on kernels before 5.7 the opening is reported everywhere; a watch that an app set on an injected or replaced folder before it was isolated goes on naming the files in it; and with a folder rule that covers UID 0 but leaves an app out (`--uid-range all --uid-excluded ...`), a new file added for that app after the folder was hidden, or through a link to the replaced folder, is still reported.

### Module Commands
| Command | Description |
| --- | --- |
| `nm module load <mod_path> [--targets="system vendor ..."]` | Inject every partition of a module (default: all known partitions). A link to a folder outside of the module is followed; what cannot be followed there is left out and named on stderr, the rest is injected, and the status is 1. Links between folders out there are followed until the paths behind them have 1 MiB together (some ten thousand files). Prints `nm_load_status=0` or `nm_load_status=1` on stderr. |
| `nm module load --all [--only=<a,b,...>] [--targets="..."]` | Load every module in `/data/adb/modules`, in name order. NoMount itself and modules with a `disable`, `remove` or `skip_mount` file are skipped; `--only` keeps the named modules. |
| `nm module unload <mod_path> [--targets="..."]` | Remove all rules belonging to a module, also those that its own scripts added for its files (they are back when the script runs again, at the latest after a reboot). The file of another module that this one had replaced comes back when that module is loaded again. What its walk leaves out outside of the module (see `load`) is named, but is no error: the rules for it go too while the file is still reached through the module. A rule whose link out there was removed or broken after the load stays until it is removed by hand or the phone reboots. Prints `nm_unload_status=0` or `nm_unload_status=1` on stderr. |
| `nm module unload --all [--only=<a,b,...>] [--targets="..."]` | Unload the same set of modules that `--all` loads. |
| `nm module list [--json] [--only=<a,b,...>] [--targets="..."]` | List the modules in `/data/adb/modules` with their injected file count, one line each: `<id>: <name>, files: <count>`, then `(disabled)`, `(skip_mount)` or `(nothing to inject)` where they apply. `--json` prints the JSON the WebUI reads. |

### General Commands
| Command | Description |
| --- | --- |
| `nm clear all` | Flush all rules and UID blocks immediately (`nm clear` alone does the same); the `block_isolated` switch stays as it is. |
| `nm clear rules` | Flush all rules (same as `nm rule clear`). |
| `nm clear uid` | Clear all isolated UIDs (same as `nm uid clear`). |
| `nm version` | Show the kernel subsystem version. |
| `nm --help`, `nm -h` | Show the usage. |
| `nm --try-lock` | Take an exclusive lock on the file open as stdin (the boot scripts' lock, e.g. `nm --try-lock <&9`): exit code `0` taken, `1` held by another process, `2` error. The lock lasts as long as that file stays open. |

### Short Forms
The first word alone also works for the common commands:
| Short form | Same as |
| --- | --- |
| `nm add <vpath> <rpath>`, `nm a ...` | `nm rule add <vpath> <rpath>` |
| `nm whiteout <vpath>`, `nm w <vpath>` | `nm rule add --whiteout <vpath>` |
| `nm del <vpath>`, `nm d <vpath>` | `nm rule del <vpath>` |
| `nm block <uid>`, `nm b <uid>` | `nm uid add <uid>` |
| `nm unblock <uid>`, `nm u <uid>` | `nm uid del <uid>` |
| `nm list`, `nm l` | `nm rule list` |
| `nm list uid`, `nm l uid` | `nm uid list` |
| `nm v`, `nm -v` | `nm version` |

### Exit Codes and Messages
Lists, the version and the usage go to stdout; every error goes to stderr.
| Exit code | Meaning |
| --- | --- |
| `0` | Done. |
| `1` | A command failed, or no command was given: an unknown or missing command prints the usage (`nm --help` and `nm -h` print it with exit code 0). |
| `3` | `nm rule add` / `nm rule del`: a path did not fit into one request; the other rules were still sent. |

Lines on stderr that scripts can match:
| Line | Meaning |
| --- | --- |
| `nm: no NoMount driver answered: errno <n>` | No driver took the request: the driver is not loaded, or `nm` does not run as root (`errno 19`). Printed once per run, for a one-page and a multipage request alike; the check whether the driver takes multipage requests prints nothing. |
| `nm: the driver refused the request: errno <n>` | The driver answered with an error. For `nm rule add` and `nm rule del` it can follow a more exact line, like the EXDEV one below. |
| `nm_load_status=<0\|1>`, `nm_unload_status=<0\|1>` | Result of `nm module load` / `nm module unload` for one module path. `nm_load_status=1` (exit code 1) also when the driver refused a rule of a later walk of a module with a dangling symlink, with an older one-page driver as with the current one, and when something was left out (`nm: <path>: errno <n>`). `nm_unload_status=1` does not stand for something left out. |
| `nm: a rule was refused: its backing is on the same filesystem as its target (EXDEV); the rest of the batch was still processed` | A rule's real path is on the filesystem it would be injected into. Printed 20 times at most in one run. |
| `nm: module load: duplicate entry exists, continuing` | `nm module load` found rules that already exist (a module loaded twice); it exits 0 unless the driver refused another rule of the module. An older one-page driver answers each request of the first walk with its first failed rule only, so a rule it refuses after a duplicate in the same request is not reported there. |
| `nm: <path>: errno <n>` | The module walk left out this file or folder behind a link that leads out of the module, or what lies in this folder, and went on: e.g. a path of more than 4095 bytes (`errno 36`), or links from folder to folder that give too many paths (`errno 7`, also for any file whose rule does not fit into one request). `nm module load` ends with status 1, `nm module unload` and `nm module list` do not. `nm module load --all` also names a module that failed this way. |
| `nm: more of this kind behind links out of the module, not named` | In folders outside of a module, 20 files and folders that were left out and 20 symlink loops are named for each module; there were more. |
| `nm: skipping symlink loop: <path>` | The module walk left out a symlink that points back into its own path. |
| `nm: invalid path: <path>` | A path could not be resolved (` (name too long)` is added for an overlong name). |

### Examples

* **Basic file injection:**
```bash
# The system thinks libfoo.so is in /vendor, but it loads from /data
nm rule add /vendor/lib64/soundfx/libfoo.so /data/local/tmp/my_lib.so
```

* **Hide a file completely (Whiteout):**

```bash
# Make the system think this configuration file does not exist
nm rule add --whiteout /system/etc/hidden_config.xml
```

* **Hide modifications from a specific app (UID Isolation):**

```bash
# App with UID 10256 will see the untouched filesystem, bypassing detection
nm uid add 10256
```

* **Advanced: Inject a file only for a specific app:**

```bash
# Only UID 10123 will see the modified build.prop
nm rule add --uid 10123 /system/build.prop /data/local/tmp/my_build.prop
```

> **Note:** Because NoMount operates entirely in RAM, manual rules or modifications created via the CLI are lost upon reboot. The metamodule handles the persistent injection of your installed modules automatically during the boot process.

## Translations

WebUI translations are managed on Crowdin. If you want to help improve or add a language, contribute here:

- [Crowdin — NoMount](https://crowdin.com/project/nomount)

### Special Thanks

* **[Kasumi](https://github.com/Anatdx/Kasumi)**: Inspiration during first versions of this project.
* **[ZQZCC](https://github.com/ZQZCC), [nleloc](https://github.com/nleloc) and [sohan-f](https://github.com/sohan-f)**: Great contributors to this project.
* **[backslashxx](https://github.com/backslashxx)**: Code optimization (binary side)
* **[KernelSU](https://github.com/tiann/KernelSU)**: Root solution.
* **All testers and contributors**: Thanks for testing this project and helping to make it stable!

### License

- Files under `kernel` directory are [GPL-2](https://www.gnu.org/licenses/old-licenses/gpl-2.0.en.html)
- All other parts except `kernel` directory are [GPL-3](https://www.gnu.org/licenses/gpl-3.0.html)

### Disclaimer

**NoMount** is a kernel modification tool intended for research and development. Modifying kernel behavior carries inherent risks. The developers are not responsible for bricked devices, data loss, or thermonuclear war.

## More KernelSU modules

Check out my other great KernelSU modules here: https://git.digtvbg.com/explore/repos?q=kernelsu-module&topic=1
