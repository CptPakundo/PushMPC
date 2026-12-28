if [ -n "$JOBS" ]; then
  for g in players setup apps-linux apps-macos companion; do case $JOBS in all|"$g"|"${g%-*}") echo "$g=true" | tee -a "$GITHUB_OUTPUT";; esac; done
else
  node schema/ci.js pick integrations
fi
