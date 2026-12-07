#!/bin/bash
# Run a local shell script on the tablet (from WSL):  bash tablet/tools/rm-run.sh script.sh
ssh rm 'sh -s' < "$1"
