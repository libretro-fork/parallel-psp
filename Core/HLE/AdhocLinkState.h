#pragma once

class PointerWrap;

// The part of a save state that a console on a frontend's link bus has more: every socket and
// blocked call, the group and its peers, GameMode and matching. netInited and ctlInited are
// whether the two libraries were, when it was saved.
// Loaded where there is no link, it is read and dropped, as other states drop their sockets.
void DoAdhocLinkState(PointerWrap &p, bool netInited, bool ctlInited);
