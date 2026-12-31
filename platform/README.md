# platform

Everything that asks the OS or a GPU driver (settings store, display, GPU vendors), behind small fact structs or interfaces that `logic/` consumes. An interface exists only where a second real back end exists or is planned, and each has a fake for its contract check.
