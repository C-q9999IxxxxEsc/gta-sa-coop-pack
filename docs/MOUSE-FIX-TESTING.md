# Menu mouse regression checks

The local fix keeps GTA 1.0 US's DirectInput mouse non-exclusive and prevents its
three menu transitions from recreating the device. It checks every patch site
before changing anything and accepts the equivalent SilentPatch instructions.
The co-op cursor uses Windows coordinates when this fix is present.

After building and installing the client, restart the game:

1. In fullscreen, load a save and check camera movement, aiming and firing.
2. Open and close Esc repeatedly, moving the mouse each time. Camera movement
   should resume immediately after every close.
3. Open F9, move the cursor, click a tab, then close it. Check camera and buttons.
4. Repeat with F2, F4 and U. Closing a window with a held mouse button should not
   fire or punch until that button has been released and pressed again.
5. Alt-Tab away and back with a menu open and closed. Check that the other
   application can use the cursor and GTA recovers on return.
6. Repeat in windowed mode and in a hosted/joined co-op session.
7. With SilentPatch installed, repeat Esc/F9 checks to verify compatibility.

Expected log: `Menu mouse fix: persistent non-exclusive DirectInput device`.
An unknown instruction at any patch site must instead log that the fix was
skipped, without partially applying it.

Compilation and static checks do not replace these interactive checks.
