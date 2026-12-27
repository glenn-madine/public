# Install Recipe Book 1.3.1

How to install each title by hand, for each site and department. It never runs an installer.

## Build
Open `InstallRecipeBook.vcxproj` in Visual Studio (C++17, x64), or run `build.bat` from an x64 Native Tools prompt.
The runtime is linked in, so the EXE needs no redistributable.

## Use
- **Search** (Ctrl+F) looks in every field. All the words have to match. Use quotes for a phrase, such as `"site a"`.
- **Duplicate** a recipe to make a version for another site or department.
- **Select two** recipes (Ctrl+click) to see only what differs.
- **Double-click a line** in "Settings to enter" to copy its value: `License server: 27000@lic01` copies `27000@lic01`.
- **Open folder** shows the media in File Explorer.
- **Used today** records the date and adds one to the count.
- Keys: Ctrl+N new, Ctrl+E edit, Ctrl+S save, F5 reload, Del delete.
- `InstallRecipeBook.exe AutoCAD "Site A"` starts with that search.

## The recipe file
By default `%USERPROFILE%\InstallRecipeBook\Recipes.json`. Use the **Recipe file** button to choose or create one elsewhere, such as a network share, so that several PCs or people can use it.

- Each save re-reads the file and changes only one recipe. If someone changed the same recipe, you're asked first.
- `Recipes.json.bak` is a copy from before the first change of each day.
- Everything except the License keys box is plain text. **Don't store passwords in it.**
- It can be edited by hand. Write `\\` for each `\`, and leave out `id` for new recipes:

      { "recipes": [
        { "title": "AutoCAD", "version": "2017", "site": "Site A", "department": "Engineering",
          "mediaPath": "\\\\server\\share\\AutoCAD_2017.ZIP", "installer": "Setup.exe",
          "settings": "License server: 27000@lic01\nInstall type: Custom",
          "prerequisites": "", "knownProblems": "", "verify": "", "notes": "" }
      ] }

## Formatting and links
**Settings to enter**, **Before you start**, **Known problems**, **How to verify** and **Notes** take formatted text from Word, web pages, Outlook and other programs. Press Edit first, then paste.

- Keeps bold, italic, underline, sizes, lists and tables. Colors are matched to a few that stay readable in both themes. Highlighting is dropped.
- Pictures and embedded files are left out.
- **Links open with a click**, or Ctrl+click while editing. Right-click for Open link and Copy link.
- In "Settings to enter", a link opens after a short pause, because a double-click copies the value instead.
- A link behind other words is written out: "setup page" becomes `setup page <https://...>`, so you always see where it goes.
- Web and mail links open in their usual program. Links to files and shares only open File Explorer. Other kinds are plain text. If a path has spaces, only the first part is underlined, but the whole path opens.
- Ctrl+B, Ctrl+I and Ctrl+U format. Ctrl+Shift+V pastes plain text.

In the file, `notes` is the plain text and `notesRtf` the formatting. The other boxes work the same way: `settings` and `settingsRtf`, and so on. If you edit the text by hand, its formatting is ignored.

## License keys
The **License keys** box is encrypted in the file. The first time you add a key, you choose a passphrase of at least 12 characters.

- Keys stay hidden until you press **Show** or **Copy**. They're left out of search, comparisons, "Copy recipe" and the Windows clipboard history.
- The passphrase works on any PC and any account. "Remember it" stores the unlocked key for your Windows account on that PC, protected by Windows.
- **There is no recovery.** If the passphrase is lost, so are the keys.
- The **Recipe file** menu can lock the keys, forget the passphrase on this PC, or change the passphrase.
- To add keys by editing the file, type them as `"licenseKeys": "ABC-123"`. They're encrypted at the next save while unlocked, or from the Recipe file menu.
- Moving a key out of another box also refreshes `Recipes.json.bak`. Other copies you made yourself still hold the old text.

Format: PBKDF2-SHA256 (600,000 rounds, 16-byte random salt) and AES-256-GCM (12-byte random nonce per value), through Windows CNG.

## Settings
`%USERPROFILE%\InstallRecipeBook\InstallRecipeBook.json`: theme, window size and position, and recipe file location.
