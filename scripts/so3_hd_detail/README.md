# HD detail repair (FIS pack)

The photo upscale model (`realesrgan-x4plus`) treats fine grain as noise. On some opaque sheets it wiped the grain out: grass, sand, mesh grates, floor tiles, clouds. In game those surfaces then look like a flat smear. Sanmite Steppe's ground (S5446/S5448) is the example; with HD on it looked worse than with HD off.

The repair keeps the 4x image and puts back what it lost: `HD' = HD + up(orig_1x - down(HD))`. Scaled back down to 1x, the result equals the disc texture again. The repair keeps the AI's edges where they were right and returns the grain where the AI erased it.

| Script | What it does |
|---|---|
| `lost.py <out.tsv>` | For every source in `fis-hd/sources.tsv`: the error between the 4x scaled back to 1x and the original, and the fine detail of each (`detail_orig`, `detail_hd`). Pure PIL, single thread, about 10 min. |
| `restore.py <hd.png> <orig1x.png> <out.png>` | Repairs one image. Alpha is left as it is. |
| `restore_batch.py <lost.tsv> <backup_dir> [--dry]` | Repairs every opaque sheet with `detail_hd / detail_orig < RESTORE_LIMIT` (default 0.35). It copies each original into `backup_dir` first and lists them in `restored.txt`. |

The pack folder is `games/so3/fis-hd`, or `SO3_FIS_HD`.

**Done on the owner's PC (2026-11-28):** 135 sheets at 0.35. Backups: `games/so3/hd-src/backup-detail-20261128`. Every one was checked by eye on a contact sheet.

**Not done:**
- The 0.35–0.60 band (201 more sheets). Some are dithered: the repair brings the dither back, where the AI's cleaner version is better. These need picking by eye.
- Sheets with clear parts: the repair puts halos on the edges of sprites (leaves, fire), so the batch skips them.
