#!/system/bin/sh
# Action button: next profile for the output playing now.
MODDIR="${0%/*}"
sh "$MODDIR/common/overtone.sh" cycle
echo ""
echo "Edit profiles in the WebUI, or in a terminal: su -c overtone help"
