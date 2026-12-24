# Interface languages

Choose **Language** at the bottom of the project selector or in the **Noggit** menu.
Select a language and click **OK**. Save any edits, close Noggit and start it again.
Cancel leaves the saved choice unchanged. English is the default.
Noggit saves the choice under `interface/language` in the user's settings.
It does not change the keyboard layout, client locale, project or database.

The 21 bundled packs cover project selection, settings, menus, tooltips,
keyboard help, terrain and texture tools, roads, lighting, water, objects,
map creation, sound, import/export and dialogs. Many new translations are
machine-generated drafts with glossary corrections. Please report unclear
labels with the language, window and original English text.

Project and client identifiers, technical node types, filenames and user data
should keep their original names. Some dynamic messages, external components
and diagnostics can still appear in English.

## Community packs

Put a UTF-8 JSON object in `languages/<code>.json` next to the executable.
Use a two or three letter lowercase language code and optionally an uppercase
region, for example `pt_BR.json`. Use the native language name for `_name`.
A pack can extend an existing language or add a new one.

```json
{
  "_name": "Dansk",
  "Language": "Sprog",
  "Requires restart": "Genstart er nødvendig",
  "Settings": "Indstillinger",
  "Road": "Vej",
  "NoggitProjectSelectionWindow::RECENT PROJECTS": "Seneste projekter"
}
```

Use the exact English Qt source string as the key. Preserve icons, line breaks,
spaces and placeholders such as `%1`. A `Context::Source` entry takes precedence
over a general source string. Missing entries fall back to built-in translations
and then English. Invalid JSON and blank strings are ignored. The English option
always restores the source language. Existing Qt catalogs can be placed in
`translations/qtbase_<code>.qm` for standard dialogs.

The bundled JSON is in `resources/catalog.json`. Build the standalone tests and
run `ctest -R interface_language --output-on-failure` to validate it.
