# Contributing

Bug reports, ideas and code are welcome.

## Report a bug

Open an issue with the version, your graphics card and driver, what you did, what you expected and what happened. A small project file helps. Look for names and paths in it first: a project stores where its media lie.

Please report a security problem privately, through *Security > Report a vulnerability* of the repository.

## Change the code

1. Build the program and run the tests ([BUILD.md](BUILD.md)).
2. Read the rules in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): one task per folder, no Vulkan or OpenColorIO outside their modules.
3. A feature comes with its test. A fix comes with a test that fails without it.
4. Remove code your change makes unnecessary.
5. Comments, names, commit messages and documents are in English.

By sending a pull request you agree that your contribution is under the [MIT license](LICENSE). Only send code, sounds, models and pictures that you may pass on under it. A new library also needs an entry in `licenses/components.json` and its license text; GPL and non-free parts cannot be accepted.
