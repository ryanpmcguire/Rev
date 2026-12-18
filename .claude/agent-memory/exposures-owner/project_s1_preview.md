---
name: s1-preview-planning-only
description: Exposures S1 was wired into the activity bar as a planning-only preview (2026-11-25); Run stays disabled until the user OKs execution
metadata:
  type: project
---

On 2026-11-25 the user asked to put the exposure/layer page in the activity bar "so we can preview how the page works as we also work on the rest of the calibration stuff". The S1 objects and page were written planning-only: no motion, light or projection; Run shown disabled ("not yet").

**Why:** the user wants to see and shape the page while calibration continues; execution waits on Capability and on the user's explicit OK for illumination/motion.

**How to apply:** treat the page as a live preview the user will critique; next stages (plan view S3, CoverageMap S4, Run) build on `App/Application/Exposures/`. Never wire Run to the machine without the user's OK. See [[exposures-plan]] in `Proceedings/Overview/Exposures/Plan.md`.
