# Contributing to ebiketerm

Thank you for your interest in contributing to **ebiketerm**.

## 1. Licensing & Dual-Licensing Model

- The public **ebiketerm** repository (Community Edition) is licensed under the **GNU General Public License v3.0 (GPL-3.0)** (see [LICENSE](LICENSE)).
- The project author retains the right to offer **ebiketerm** and derivative commercial editions (such as Business Edition / enterprise overlays) under separate commercial license terms.

## 2. Contributor License Agreement (CLA)

By submitting a Pull Request, patch, issue attachment, or other contribution ("Contribution") to this repository, you agree to the following terms:

1. **Grant of Copyright License:** You grant the project copyright holder(s) a perpetual, worldwide, non-exclusive, no-charge, royalty-free, irrevocable copyright license to reproduce, prepare derivative works of, publicly display, publicly perform, sublicense, and distribute your Contribution and such derivative works under the GPL-3.0 **and** under any other license terms (including commercial/proprietary licenses).
2. **Grant of Patent License:** You grant the project copyright holder(s) and recipients of software distributed by the project a perpetual, worldwide, non-exclusive, no-charge, royalty-free, irrevocable patent license to make, have made, use, offer to sell, sell, import, and otherwise transfer your Contribution, where such license applies only to patent claims licensable by you that are necessarily infringed by your Contribution alone or by combination of your Contribution with the project.
3. **Originality & Authority:** You represent that you are legally entitled to grant the above licenses, that your Contribution is your original creation (or that you have explicitly identified any third-party code and its compatible license), and that if your employer has rights to intellectual property that you create, you have received permission to make this Contribution.
4. **No Obligation:** You understand that the decision to include your Contribution is entirely at the discretion of the maintainers, and your Contribution is provided on an "AS IS" basis without warranties of any kind.

## 3. Technical Guidelines

- **CAN Protocol (`proto/ebiketerm_proto/`):** Maintain strict backward compatibility. Do not change existing CAN IDs or `SETTINGS_WR` keys; append new definitions only.
- **NVS Structs (`EbikeSettings`, `EbikeStats`, `DispSettings`):** Never reorder, resize, or remove existing fields. Append new fields only at the end.
- **Core Affinity (`lower/`):** Keep real-time CAN and 500 Hz drive control tasks pinned to Core 1 with zero blocking I/O or flash writes.
- **Verification:** Ensure both `lower/` (ESP32-S3) and `display/` (ESP32-C6) build cleanly with ESP-IDF before opening a Pull Request.
