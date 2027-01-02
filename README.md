# Dwell

A small screen-time tracker for Windows. Dwell records which app is in front while you use the
computer, and shows where your time went by day, week, year or any range of days. An optional
browser extension adds the website you are on, so "Chrome, 3 hours" becomes the sites that made
it up.

Everything stays on your computer: your time in one SQLite file, your settings in the registry.
Nothing is sent anywhere.

## What it does

- **Tracks the app in front.** It reacts to Windows events (the foreground window, locking,
  sleep) rather than polling, pauses after 3 minutes without input, and writes to disk about once a minute.
- **Shows five views.** Today, Weekly review, Apps, Year and a custom Range, each on one page that
  scales to the window with no scrolling. Each of your eight most used apps keeps its own colour
  everywhere.
- **Daily limits.** Set a limit for an app, a kind of app, or a website. A small clock beside its
  name shows how much is left, and Windows notifies you once on the day you pass it.
- **Light and dusk themes**, with quiet click sounds you can turn off.
- **CSV export** of the day, week, year or range you are looking at.
- **Share cards.** A card of your day or week (the total, a chart, your top five apps and sites)
  to screenshot, or to copy or save as an image for a post or a chat.
- **Websites, optional.** With the extension, Dwell records the site in the active tab of the
  focused browser window only. Background tabs and other windows never count. Only the host name
  (such as `youtube.com`) is recorded, never the full address or page title. Click the extension
  for your time on the current site, set its limit, or stop tracking it.

## Install

You need Windows 10 or 11 (64-bit). For websites, you also need Google Chrome, Microsoft Edge or
Brave; Firefox is not supported.

1. Download `Dwell-<version>.zip` from this repository's **Releases** page, and extract it.
2. Double-click **`Install Dwell.cmd`**.

That's it. The installer needs no administrator rights and only changes things for your Windows
user:

- It copies the programs to `%LOCALAPPDATA%\Programs\Dwell`.
- It adds **Dwell** to the Start menu.
- It starts tracking now, and every time you sign in. You can switch that off in Task Manager
  (Startup apps, where Dwell is listed as **Dwell-Tracker**) or from Dwell's own menu; both are
  the same switch.
- It adds Dwell to **Settings > Apps > Installed apps**, where you can uninstall it.
- It asks whether you want websites too, and if so, opens your browser's extensions page and
  tells you the three clicks to make there (see below).

Windows may warn you that the file came from the internet or isn't recognised, because Dwell
isn't signed. Choose **More info**, then **Run anyway**. You can read [`install.ps1`](install.ps1)
first: it is the whole installer.

To update, download the new zip and run **`Install Dwell.cmd`** again. Your data and settings stay.

### Adding websites

Browsers only let you add an extension that isn't from their store by hand. The installer opens
the extensions page and copies the folder's path for you. Then:

1. Turn on **Developer mode**.
2. Click **Load unpacked**.
3. Paste the path into the folder window and choose **Select Folder**.

If you use several browser profiles, do this once in each one; Dwell merges them into one
timeline. Incognito windows are never tracked.

## Using Dwell

Dwell runs in the background: its clock icon sits in the notification area, by the clock
(at first under the ^ arrow; drag it onto the taskbar to keep it in view). Click the icon, or
open **Dwell** from the Start menu, to see your time. Right-click the icon to switch starting at
sign-in on or off, or to stop tracking.

| Key | Does |
|---|---|
| 1 to 5 | Switch view |
| Left, Right | Previous or next day, week or year |
| Home | Back to today |
| D | Light or dusk theme |
| M | Click sounds on or off |
| Esc | Close a menu, popover or the calendar |

Right-click an app for its menu, including its daily limit. Right-clicking anywhere else shows
the settings that aren't about one app. Click the extension's icon in your browser for your time
on the current site.

## Uninstall

Go to **Settings > Apps > Installed apps**, find **Dwell**, and choose **Uninstall**. It stops the
tracker and removes the programs, the Start menu entry and the startup entry. It then asks whether
to delete your recorded time and settings too; by default they are kept. Remove the extension from
your browsers' Extensions page yourself.

## Where your data is

Your time is in `%LOCALAPPDATA%\Dwell`, separate from the programs:

| File | Contents |
|---|---|
| `dwell.db` | The sessions (app, start, end) and the site rows, in SQLite. |
| `tracker.log` | A line each time the tracker starts, a line each time a daily limit is passed (naming the app or site), and any problems, such as a failed write. Over 1 MB it moves to `tracker.log.1`. |
| `web.log` | Problems the browser helper had, if any. |

Settings (theme, sounds, limits, sites you chose not to track) are in the registry under
`HKCU\Software\Dwell`.

## Build from source

You need [MSYS2](https://www.msys2.org/) with its UCRT64 toolchain, CMake and Ninja. After
installing MSYS2, open the **MSYS2 UCRT64** shell and run:

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
```

SQLite is included (`sqlite3.c` and `sqlite3.h`, the public-domain amalgamation). Then, in the
project folder:

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build
```

This makes three programs in `build\`:

| Program | What it is |
|---|---|
| `Dwell-Tracker.exe` | Runs in the background and records the app in front. |
| `viewer.exe` | The window where you look at your time. |
| `dwell-web.exe` | The helper the browser extension talks to. You don't run it yourself. |

They are linked statically, so they need no MSYS2 files. To install what you built, double-click
**`Install Dwell.cmd`** in the project folder: it takes the programs from `build\`. To make the
zip for a release, run `.\package.ps1` in PowerShell; it writes `.dist\Dwell-<version>.zip`.
The version comes from `dwell.rc`.

`CMakeLists.txt` also has settings for Visual Studio (MSVC), but only the MSYS2 build has been
tested.

## Check it yourself

You don't have to take the privacy claims on trust. The parts that decide what is recorded are
short:

- [`tracker.cpp`](tracker.cpp), about 650 lines, records the app in front: its program name (such
  as `chrome.exe`) with a start and end time. Nothing else: no window titles, no keystrokes, no
  screenshots.
- [`extension/background.js`](extension/background.js) is what the browser runs. It sends only
  the host name of the active tab, and only to `dwell-web.exe` on your computer.
- [`web.cpp`](web.cpp), about 560 lines, receives that host name and writes it to `dwell.db`.

There is no networking code. None of the programs uses a network API or links a network library
(see `target_link_libraries` in [`CMakeLists.txt`](CMakeLists.txt)). The extension cannot see page
content and sends no web requests. Its permissions are `tabs`, to read the active tab's address
(Chrome shows this as "Read your browsing history"), `nativeMessaging`, to talk to
`dwell-web.exe`, and `favicon`.

`viewer.cpp` is long, but it only reads `dwell.db` and draws it. A list of its sections is at the
top of the file.

## How it fits together

```
 Dwell-Tracker.exe ──writes──▶ dwell.db ◀──reads── viewer.exe
                                  ▲
 extension ──host name──▶ dwell-web.exe (writes site rows, answers the popup)
```

- `tracker.cpp` listens for foreground changes with `SetWinEventHook`, uses one 15-second timer
  for idle detection and flushing, and writes finished sessions in batches.
- `viewer.cpp` draws everything with Direct2D and DirectWrite.
- `web.cpp` is a native-messaging host. The browser starts it and it waits on standard input,
  so it uses no CPU between messages.
- `dwell.h` holds the code the three programs share.
- `dwell.rc` builds in the icon (`dwell.ico`) and each program's name and version; `tracker.rc`,
  `viewer.rc` and `web.rc` name the program.
- `install.ps1` is the installer and uninstaller; `package.ps1` makes the release zip.

## Licence

Dwell is not open source. Its code is public so you can read exactly what it records and check
that nothing leaves your computer.

You may read the code, and build and run Dwell for your own personal use. You may not
redistribute it, in original or modified form, or use it in another product, without written
permission. See [LICENSE](LICENSE).

## Credits

- [SQLite](https://sqlite.org/), public domain. Dwell's licence does not cover `sqlite3.c` and
  `sqlite3.h`.
- The click sound in `sounds.h` is cut from a recording downloaded from
  [Pixabay](https://pixabay.com/) (`dragon-studio-button-press-382713.mp3`), used under Pixabay's
  Content License. Dwell's licence does not cover it.
