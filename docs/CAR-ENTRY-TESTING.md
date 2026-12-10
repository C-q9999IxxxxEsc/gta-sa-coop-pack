# Co-op driver-seat regression checks

Install the patched client on both PCs and repeat as host and as joining player.
No network packet format has changed.

- With friendly fire off, let one player take the wheel, then press the normal
  enter key beside the driver's door on the other PC. The second player must
  choose a passenger seat without pulling the driver out.
- Repeat with friendly fire on, with G, and with a controller's enter button.
- Begin walking to an empty car as driver, then let the friend sit down first.
  The pending driver task must change to a passenger task on both screens.
- Repeat with network latency, so a driver-entry request reaches the driver's PC
  after that player has sat down. The remote animation must not carjack them.
- Repeat with a full car or a vehicle without passenger seats. The entrant must
  stay outside instead of ejecting the driver.
- With three players, occupy the front passenger seat, then enter with the third.
  A passenger seat reported by the network must not be treated as free merely
  because its local copy is not seated yet.
- Check that entering empty cars and carjacking NPCs still works.
- Check scripted vehicle entry and normal vehicle exits during a story mission.

Logs should show the passenger redirect on the entrant and/or the receiving PC.
After a driver's task changes to a passenger task in the same car, a new
`G_PLAYER_ENTER_CAR` message must be sent with that passenger seat.

These are interactive regression scenarios, not tests already performed.
