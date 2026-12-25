# Security Policy

## Supported Versions

Security fixes are provided for the latest major release series only:

| Version | Supported |
| --- | --- |
| `5.x` (latest) | :white_check_mark: Yes |
| `< 5.0.0` | :x: No |

---

## Scope

Security reports are especially relevant for:

- **`OStimGTA_Installer.exe` / `tools/`** — archive extraction (e.g., path traversal / Zip Slip in `.zip` or `.7z` pack imports), remote download handling, or command execution.
- **`OStimGTA.asi` / `libostimgta.so`** — memory corruption triggered by untrusted `.oanim` / JSON / INI files or pack metadata.

Ordinary gameplay bugs, animation glitches, or crashes caused by incompatible mod loaders should be reported via the regular **Bug Report** issue template instead.

---

## Reporting a Vulnerability

**Please do not open a public GitHub Issue for security vulnerabilities.**

Instead, use **GitHub Private Vulnerability Reporting**:

1. Go to the **Security** tab of this repository.
2. Click **Advisories** → **Report a vulnerability**.
3. Provide a clear description of the issue, affected version, and minimal reproduction steps or proof-of-concept.

You can expect an initial acknowledgement as soon as the maintainer reviews the report. Please allow reasonable time for investigation and a patched release before public disclosure.
