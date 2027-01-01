# Security

## Report a problem

Please use GitHub's private report and do not open a public issue: the tab Security of this repository, then "Report a vulnerability". Only you and we can read it.

Tell us:

- which part of JAGE Hub is affected, and on which system
- the version, as `jage-hub hub status` prints it, or the commit
- the steps or a file that shows the problem
- what somebody could do with it

You get an answer from a person. We tell you what we found and name you in the notes of the fix if you want that. Please give us the time to fix it before you publish it.

## What counts

- a feed, an access file, a package or a project that runs code or reads other files when the Hub reads it
- a way around the signature of an engine, a package or an update
- an install, an update or an uninstall that writes or removes something outside its own folders
- a key or password in this repository

A crash without such an effect is a normal issue.

## Which versions get a fix

Fixes go into the newest state of the `main` branch.
