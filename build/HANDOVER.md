# Row 1590 part C: BLOCKED (lane 4728). Branch lane4726-uilayout-uni holds the work, NOT mergeable as is.
- uilayout converted to &uni (13 tests pass, 3 examples build), but its dependents cannot follow:
  textedit's examples/editordemo and editgizmo's examples/sceneedit pass `layout(ui, &uni m)` a measure closure that
  captures `font`/`atlas`. Under &uni ui that is Error 1168 ("'*ui' is borrowed ..., caller reads 'm'") = row 1591 part D's refusal
  (textedit pump/refresh: 3 sites in uilayout widgets2 placeTooltip->updateGlobals, textedit handle, draw). Named lifetimes
  ('a on ui and m) give Error 1085 or the same 1168. Putting the generic layout fns back to `ui: &mut Ui` fails Error 1034
  (`ui.nodes[id].x = ..` needs uni). So layout()/closure users need D's answer first.
- msdftext: layoutText/Atlas can't be &uni: layoutText is called from closures capturing atlas (Error 1120/1034 when lending &uni
  from a captured reference), and Selector.reset/addEdge are called on `&uni sels[ci]` of a List (List `[]` gives &mut only).
  msdftext left at master.
- facerig: all fn signatures `&mut`->`&uni` (6 tests pass) but pegasus3d callers (mannequin.cone:260 applyFace(&mut pose),
  viewactor.cone:1556 rig.update(dt,&mut lk.frame), rig methods through lk) hold `&mut`; &mut does not pass to &uni (Error 1013), so it
  is not safe to land unverified. Commit is in branch history (facerig and msdftext: one-holder signatures say &uni).
