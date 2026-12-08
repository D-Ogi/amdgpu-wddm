# Correction to the E82 result

"BC-250 unit A" in `RESULT.md` names the board of the contributor of this experiment. It is not unit A of this
project. The results are not measured on our hardware, so fact [M980](../../../docs/facts/games.md#m980) has the
status `HYPOTHESIS`.

The package comparison (`stock-comparison.json`) includes DXVK and Vulkan ICD changes that are not part of the three
settings. The comparison on one package (`same-package-comparison.json`) changed the three settings together. It has
no raw clock traces and no record of the switch values or of the driver counters.

The original files remain unchanged.
