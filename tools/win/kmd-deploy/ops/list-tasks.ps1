# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
Get-ScheduledTask | Where-Object { $_.TaskName -like 'BC250*' } | ForEach-Object { '{0} {1} {2}' -f $_.State, $_.TaskName, $_.TaskPath }
