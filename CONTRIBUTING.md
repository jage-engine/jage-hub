# Taking part in JAGE Hub

Thank you for wanting to help. The most useful thing you can send is a good report. This page says how, and how somebody becomes a contributor.

## What belongs here

This repository holds the Hub: its window, its commands, its packages and their tests. The engine, its editor, its templates and its manual live in the [repository of the engine](https://github.com/jage-engine/jage-engine). A fault that shows without the Hub, for example with `jage editor`, belongs there.

## Report a bug or request a feature

Open an issue. A form asks for what we need:

- the version, as `jage-hub hub status` prints it, or the commit you built
- your system
- the steps that show it
- the project, if it needs a certain one, because we fix fastest what we can start ourselves
- the messages in the window or the terminal, and the log. The page About shows its folder.

For a feature request, tell us first what you want to do and then how it could look.

Security problems do not belong in an issue. [SECURITY.md](SECURITY.md) says how to report them.

## Why pull requests are closed to outsiders

We test every change on every system we support. Reviewing and testing an unsolicited pull request often takes more time than writing the change ourselves. So only contributors we invited can open a pull request. They open it here, and we merge accepted changes here.

You can attach a patch to an issue as a suggestion. We read it as part of the report. If we want to use it as it is, we ask for your consent to the [contributor license agreement](CONTRIBUTOR-AGREEMENT.md) first. Whoever sends a patch answers for it and can explain every line of it, whatever tool wrote it.

## About AI tools

We use AI tools ourselves, and you may too. The bar is the same for everybody, and it is the same for our own work:

- **Understood.** You can say why the change is right and what else it touches.
- **Tested.** You ran it and say on which system.
- **Small.** It holds what the bug or the feature needs and nothing around it.
- **One subject.** Two bugs are two issues.

We close reports and patches that nobody checked before sending them, without a long answer. A report about a bug that you did not see yourself is one of those.

## Become a contributor

We invite people whose reports are good again and again. You do not have to apply. With the invitation comes the [contributor license agreement](CONTRIBUTOR-AGREEMENT.md): your work stays yours, everybody may use it under the Apache License, and SilentFuture may also use your code under other licences. If your employer owns what you write, your employer has to agree.

Send only work that you wrote or may pass on. Do not copy code from another engine, whether its source is open to read or not, and do not write code from reading it. Do not send anything you know under a confidentiality agreement, such as the documents of a console maker.

## Make a change as a contributor

A large change, such as a new page, a new library or another file format, begins as an issue, so that we agree on it before you spend your time.

1. Make a branch and build the Hub as the [README](README.md) shows.
2. Change the code, its test and its part of [docs/development.md](docs/development.md) in one commit.
3. Run the tests of the part you touched. For the project list on a Mac: `ctest --preset macos-clang -R '^hub\.projects'`.
4. Run the quick checks below.
5. Open the pull request and fill in the form.

```sh
ctest --preset macos-clang -R 'style_lint|design_lint|console_terms|references|asset_licences|native_ui'
```

GitHub builds your pull request on Linux, macOS and Windows and runs the tests that draw nothing. A maintainer reads the change and puts that very commit on `main` once the job `ready` is green. GitHub refuses a commit there that is not.

What we look at:

- A bug fix comes with a test that fails without your change.
- A new feature works on every system the Hub runs on, or says why not.
- Code reports a failure by its return value. The Hub has no exceptions and no run-time type information.
- Reading, downloading and asking an engine happen in the background, so the window never stands still.
- The Hub starts an installed engine through its `jage ... --json` commands alone.
- Comments are short and say what the code cannot say.
- Text is in English.

## Be kind

Talk about the work, not about the person. We remove comments that insult or threaten somebody, and we close the door to people who go on with it. If something happens to you here, write to support@jage.io.
