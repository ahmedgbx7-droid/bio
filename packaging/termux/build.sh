TERMUX_PKG_HOMEPAGE=https://github.com/ahmedgbx7-droid/bio
TERMUX_PKG_DESCRIPTION="Simple version control in one C file that also speaks git"
TERMUX_PKG_LICENSE="GPL-3.0"
TERMUX_PKG_LICENSE_FILE="LICENSE"
TERMUX_PKG_MAINTAINER="@ahmedgbx7-droid"
TERMUX_PKG_VERSION="0.2"
TERMUX_PKG_SRCURL=https://github.com/ahmedgbx7-droid/bio/archive/refs/tags/v${TERMUX_PKG_VERSION}.tar.gz
TERMUX_PKG_SHA256=5652b124db8bd45c53915b5525c864a02030340a5b715a6e5a92a8987d2aada6
TERMUX_PKG_AUTO_UPDATE=true
# clang is needed at run time: bio compiles the plugins you write.
TERMUX_PKG_DEPENDS="clang, git"
TERMUX_PKG_BUILD_IN_SRC=true

termux_step_make() {
	$CC $CFLAGS $CPPFLAGS $LDFLAGS bio.c $(find src -name '*.c' 2>/dev/null) -o bio -ldl
}

termux_step_make_install() {
	install -Dm700 bio "$TERMUX_PREFIX/bin/bio"
}
