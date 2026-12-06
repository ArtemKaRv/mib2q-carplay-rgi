#!/bin/sh
trap '' 2
export PATH=.:/proc/boot:/bin:/usr/bin:/usr/sbin:/sbin:/mnt/app/armle/bin:/mnt/app/armle/usr/bin:/mnt/app/armle/sbin:/mnt/app/armle/usr/sbin
export LD_LIBRARY_PATH=/lib:/mnt/app/root/lib-target:/eso/lib:/mnt/app/usr/lib:/mnt/app/armle/lib:/mnt/app/armle/lib/dll:/mnt/app/armle/usr/lib
unset LD_PRELOAD

D=${0%/*}
name=${0##*/}
/bin/sh "$D/../custom.sh" "${name%.sh}"
status=$?
echo ""
echo "Now you can go back..."
trap - 2
exit "$status"
