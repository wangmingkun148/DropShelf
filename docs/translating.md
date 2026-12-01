# 翻译 DropShelf / Translating DropShelf

[English below](#english)

DropShelf 内置简体中文和英文（见 `native/src/strings.def` 与 `native/src/strings.c`），其他语言通过 JSON **语言包** 扩展，放到指定目录即可生效，无需修改代码或重新编译。

## 制作语言包

1. 点击主窗口右下角版本号打开“关于”窗口，在“语言包”一栏点“导出翻译模板”，保存 `template.json`：
   - `strings`：键为原文，值为空字符串，填入对应译文即可。
   - `reference`：同一条目的另一种内置语言对照，加载时会忽略。
   - `from`：基准语言（`zh` 或 `en`），导出时与当前界面语言一致。
2. 将 `name` 改为目标语言的自称（如 `日本語`），填完 `strings` 后以语言代码重命名文件（如 `ja.json`、`zh-TW.json`）。
3. 将文件放入“关于 → 语言包”显示的目录（Windows 默认为 `%LOCALAPPDATA%\DropShelf\Languages`），或程序同级目录的 `Languages` 文件夹。
4. 重新打开主窗口后，“常规”页会出现“语言包”选项，选择即可生效；修改文件后重新打开主窗口即可刷新译文。

```json
{
  "name": "日本語",
  "from": "zh",
  "strings": {
    "置物架": "シェルフ",
    "已添加 {0} 项": "{0} 件追加しました"
  }
}
```

## 注意事项

- 带占位符的文本中，`{0}`、`{1}` 表示参数位置，译文可调整顺序；像 `{0:0.#}` 中的格式后缀可保留也可省略。
- 如需显示字面花括号，写成双花括号（`{{files}}` 显示为 `{files}`）；不含占位符的纯文本无需转义。
- 未填写或留空的条目会回退为原文；若后续版本改动了原文，对应旧条目也会回退为原文，可重新导出模板对照更新。
- 译文中引用了不存在的占位符（如 `{5}`）时，该条自动回退为原文。
- 以英文为基准时，部分计数参数已拼好单复数短语（如 `3 items`）；以中文为基准时参数仅为纯数字和名称，没有复数变化的语言建议以中文为基准翻译。
- 语言包仅包含纯文本数据，不支持可执行代码；单个文件大小上限为 2 MB。

欢迎将制作好的语言包提交到仓库的 `Languages` 目录。

---

<a id="english"></a>

## English

DropShelf ships with Simplified Chinese and English built in (`native/src/strings.def` and `native/src/strings.c`). Additional languages are loaded from JSON **language packs**, with no code changes or rebuild required.

### Creating a language pack

1. Click the version number at the bottom right of the main window to open **About**, then click **Export template** in the **Language pack** row to save `template.json`:
   - `strings`: maps each source string to an empty value for your translation.
   - `reference`: the same entry in the other built-in language for context (ignored at runtime).
   - `from`: the base language (`zh` or `en`), matching whichever language is active when you export.
2. Set `name` to the language's native name (e.g., `Deutsch`), fill in `strings`, and rename the file to its language code (e.g., `de.json`).
3. Place the file in the folder shown in **About → Language pack** (`%LOCALAPPDATA%\DropShelf\Languages` on Windows), or in a `Languages` folder next to the executable.
4. Reopen the main window and select your pack under **General → Language pack**. Reopen the main window to pick up edits.

### Rules

- Keep `{0}`, `{1}`, etc. where parameters belong; you may reorder them. Format specifiers such as `{0:0.#}` can be kept or omitted.
- Double curly braces to output literal braces (`{{files}}` renders as `{files}`). Plain strings without placeholders do not need escaping.
- Empty entries fall back to the source string. If a future update changes a source string, its old translation stops matching and falls back until you export a fresh template.
- Entries referencing an invalid placeholder index (such as `{5}`) fall back to the source string safely.
- When translating from English, some count arguments are already formatted with singular/plural nouns (such as `3 items`). Chinese templates pass plain numbers and names, which works better for languages without plural inflections.
- Language packs are plain data only and are capped at 2 MB.

Contributions are welcome in the repository's `Languages` directory.
