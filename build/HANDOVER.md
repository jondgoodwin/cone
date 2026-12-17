# Handover, lane 4742 (row 1596, M1, "Ruling on part M1"), 16 Dec
Worktree C:/src/cone-wt-4742, branch lane4742-uni-m1 (from 7c5f1e922 + origin/master merged). Scripts: C:/src/zz-lane4742-s (run.sh <tag> pkgs -> run-<tag>.out and logs/<tag>-<pkg>.log, ~5 s per package; errfn.py <log> maps each error to its fn; revert.py <file> name... puts the first param's &uni back to &mut; strip.py already ran). Compiler copied from C:/src/cone build into build/x64-release. The shell hook blocks `sed -i` and scripts that write files typed inline: use the Edit tool, or a script file made with Write.

## Done (all `congo check` clean, logs c3/c6)
All 89 casts stripped mechanically (strip.py), then fixed without a cast:
- walkgait: feet copied in and out of placeFoot; beginSwing/aimLanding/placeFoot take &uni Foot.
- tweenstack: advanceNode, stepLeaf, stPut, stSet, retargetSpring back to `&mut Running` (`shared: entry and its owner`: advanceNode gets `&r.root`, a part of r).
- audiomixer: master read per sample. englishphonemes: neighbours read before tk. netmsg: SimulatedPair.stop is `self: &uni` (sync recv is &uni).
- rigiddynamics joint.cone: warmStartJoint, solveHingeAlign, solveSliderPerp, solveAngularLimits, solveLinearLimits, solveDistance, solveEllipse, linApply, linApplyVec, angApply, angApplyVec back to `w: &mut World` (`shared: entry and its owner`: j is a joint of w.joints and w is lent to linApply while j is read).
- rigiddynamics world.cone: sleep, addJoint (a joint may join a body to itself, so the bodies are taken one after the other), breakJoints, buildConstraints (second lookup by cell `self.bd(ia).color = ...`), updateContacts (sensorA read early), sweepActive (new: sweepContacts over the field `active`), continuous, updateSleep: reads into lets above, and a second lookup by cell for a contact's two bodies.
- Report question: can two bodies of one contact be the same body? No (a contact is between two different bodies; the compiler can't know, hence the lookups). A joint may join a body to itself (addJoint). Two joints of one step: not looked at yet.

## Left (in order)
1. render (15 casts stripped, 19 errors in logs/c1-render.log; pool slots `&mut X[h.slot]`: try `match` on `borrowUniAt(i)` (not `.unwrap()`, Error 1064) or `&uni xs.viewUni()[i]`; post.cone `&groups[..]` casts; growBuffer is HiZ.growBuffer). Then renderxr, msdftextgpu (`&overlayPipeline as *RenderPipeline as &RenderPipeline` stripped; errors are 1168 for a field lent beside self: take the field in a let, or make the callee a function of the fields), strandflow (5 `viewUni()[g].body` casts stripped; recheck now that rigiddynamics is clean), arena (`(&uni ar as *Arena) as &mut Arena` stays: master had `(&mut ar as *Arena) as &mut Arena`, a raw-pointer place already; the count command shows 1 for it).
2. `bash run.sh c7 $(cat changed.txt)` (all changed pkgs) and deps.txt (80 dependents, two batches of 40); fix.
3. The 15 packages whose tests or examples no longer compile, and `congo test` of the touched packages (tst.sh/runt.sh in the scripts folder; env as protocol-parts/build-and-baseline.md).
4. Count: `python -I C:\src\zz-probe-uni\count-mut-fns.py` (usage in the file), and `git diff origin/master HEAD -- 'packages/*/src/*.cone' | grep -E '^\+' | grep -cE 'as [*][^;]* as &'` (expected 1, the arena line).
5. pegasus3d check (peg.sh in the scripts folder; its paths still say cone-wt-4719 in places) and the list for 3D Web: each fn where pegasus3d alone keeps `&mut` (sculpt/mesh `problems` params and others; see the 4725 addendum in C:/src/cone-wt-4719/build/HANDOVER.md), with the pegasus3d file and line.
6. Push the branch, report. NO PR (wait for W326).
If more than a tenth of the lines stay, report the reasons by kind. Log per Briefs/row-1555.md "Log".
