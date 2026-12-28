sh integrations/mpv/tests/mpv-integration.tests.sh
sed 's|sh "$tool"|dash "$tool"|g' integrations/mpv/tests/mpv-integration.tests.sh > integrations/mpv/tests/_dash.sh && dash integrations/mpv/tests/_dash.sh
