sh integrations/linux/tests/setup.tests.sh
sh app/components/build.sh /tmp/pushmpc-components && python3 scripts/run-tests.py --args=/tmp/pushmpc-components component_fetch_test
sed 's|^SH=sh$|SH=dash|' integrations/linux/tests/setup.tests.sh > /tmp/setup-dash.sh && grep -q '^SH=dash$' /tmp/setup-dash.sh && dash /tmp/setup-dash.sh
