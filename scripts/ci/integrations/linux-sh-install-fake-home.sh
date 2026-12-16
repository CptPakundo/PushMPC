sh integrations/linux/tests/install.tests.sh
sed 's|sh "$pkg/install.sh"|dash "$pkg/install.sh"|' integrations/linux/tests/install.tests.sh > integrations/linux/tests/_dash.sh
grep -q 'dash "$pkg/install.sh"' integrations/linux/tests/_dash.sh
dash integrations/linux/tests/_dash.sh
