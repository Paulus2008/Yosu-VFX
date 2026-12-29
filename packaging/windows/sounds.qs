// The sound library is ticked at first. Without a window: soundLibrary=false leaves it out.
function Component() {}

Component.prototype.isDefault = function() { return installer.value("soundLibrary") !== "false"; }
