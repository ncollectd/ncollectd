{
  lib,
  stdenv,
  fetchurl,
  callPackage,
  cmake,
  pkg-config,
  bison,
  flex,
  gperf,
  jdk_headless,
  libcap,
  lvm2,
  python3,
  testers,

  # `null` builds every supported plugin, a list of plugin names builds
  # only those:
  #
  #   ncollectd.override { enabledPlugins = [ "cpu" "memory" "write_http" ]; }
  enabledPlugins ? null,

  # The flake builds the checked out tree instead of a release tarball.
  version ? "0.0.0",
  src ? null,
  # Date shown by the manual pages when `src` has no VERSION file.
  releaseDate ? "01 January 1970",
}:

let
  plugins = callPackage ./plugins.nix { inherit enabledPlugins; };
in
stdenv.mkDerivation (finalAttrs: {
  pname = "ncollectd";
  inherit version;

  src =
    if src != null then
      src
    else
      fetchurl {
        url = "https://ncollectd.org/files/ncollectd-${finalAttrs.version}.tar.xz";
        # Set the hash of the release tarball here.
        hash = lib.fakeHash;
      };

  # The version is taken from `git describe` or from the VERSION file of the
  # release tarballs. There is no git in the sandbox.
  postPatch = ''
    if [ ! -e VERSION ]; then
      echo '${finalAttrs.version};${releaseDate}' > VERSION
    fi
  ''
  + lib.optionalString (stdenv.hostPlatform.isLinux && plugins.has "lvm") ''
    substituteInPlace src/plugins/lvm/lvm.c \
      --replace-fail '"/usr/sbin/lvm"' '"${lib.getBin lvm2}/bin/lvm"'
  '';

  nativeBuildInputs = [
    cmake
    pkg-config
    bison
    flex
    gperf
  ]
  ++ plugins.nativeBuildInputs;

  buildInputs = lib.optionals stdenv.hostPlatform.isLinux [ libcap ] ++ plugins.buildInputs;

  # FindJNI and FindJava of cmake look for the JDK here.
  env = lib.optionalAttrs (plugins.has "java") { JAVA_HOME = jdk_headless.home; };

  cmakeFlags = [
    (lib.cmakeBool "ENABLE_WERROR" false)
    # The daemon reads /etc/ncollectd.conf and keeps its state in /var, but
    # nothing can be installed there: the default configuration file goes to
    # the documentation and the state directories are created at run time.
    (lib.cmakeFeature "CMAKE_INSTALL_SYSCONFDIR" "/etc")
    (lib.cmakeFeature "CMAKE_INSTALL_LOCALSTATEDIR" "/var")
    (lib.cmakeBool "INSTALL_STATE_DIRS" false)
    (lib.cmakeFeature "NCOLLECTD_CONFIG_INSTALL_DIR" "${placeholder "out"}/share/doc/ncollectd/examples")
  ]
  ++ lib.optionals (plugins.has "java") [
    # libjvm.so is not in a standard library directory and cmake removes
    # the path to it when installing: keep it, java.so cannot be loaded
    # without it.
    (lib.cmakeBool "CMAKE_INSTALL_RPATH_USE_LINK_PATH" true)
  ]
  ++ lib.optionals (plugins.has "python") [
    (lib.cmakeFeature "PYTHON_CONFIG" "${lib.getDev python3}/bin/python3-config")
  ]
  ++ plugins.cmakeFlags;

  outputs = [
    "out"
    "man"
  ];

  passthru = {
    inherit enabledPlugins;
    tests.version = testers.testVersion {
      package = finalAttrs.finalPackage;
      command = "ncollectd -h";
    };
  };

  meta = {
    description = "Statistics collection and monitoring daemon";
    homepage = "https://ncollectd.org/";
    license = lib.licenses.gpl2Only;
    platforms = lib.platforms.linux ++ lib.platforms.darwin;
    mainProgram = "ncollectd";
  };
})
