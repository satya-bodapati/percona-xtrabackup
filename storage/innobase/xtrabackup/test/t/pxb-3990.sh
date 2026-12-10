########################################################################
# PXB-3990: xtrabackup must not depend on protobuf or abseil
#
# xtrabackup does not use protobuf. It used to be linked to
# libprotobuf-lite, which loads the abseil libraries, only because of
# server replication code that xtrabackup never runs. Check that the
# binary no longer needs either library.
########################################################################

. inc/common.sh

deps=$(ldd $XB_BIN)

if echo "$deps" | grep -E 'libprotobuf|libabsl'
then
    die "xtrabackup is linked to protobuf or abseil"
fi

# Nothing in the link pulls them in indirectly either
if echo "$deps" | grep 'not found'
then
    die "xtrabackup has unresolved library dependencies"
fi
