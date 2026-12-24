given=$RELEASE_RUN; [ -n "$given" ] || [ "$RELEASE" = skipped ] || given=$THIS_RUN
echo "given=$given" >> "$GITHUB_OUTPUT"
[ "$LOOKUP" != true ] || bash scripts/ci-find-artifact.sh pushmpc-release "$given"
