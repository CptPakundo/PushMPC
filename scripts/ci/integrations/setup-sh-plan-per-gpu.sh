sh integrations/linux/tests/setup.tests.sh
sed 's|^SH=sh$|SH=dash|' integrations/linux/tests/setup.tests.sh > /tmp/setup-dash.sh && grep -q '^SH=dash$' /tmp/setup-dash.sh && dash /tmp/setup-dash.sh
