{
  config,
  lib,
  pkgs,
  ...
}:

let
  cfg = config.services.ncollectd;

  minimalPackage = cfg.package.override {
    enabledPlugins = lib.unique ([ "log_file" ] ++ builtins.attrNames cfg.plugins);
  };

  package = if cfg.buildMinimalPackage then minimalPackage else cfg.package;

  indent = text: lib.concatMapStringsSep "\n" (line: "    ${line}") (lib.splitString "\n" text);

  pluginBlock =
    name: text:
    let
      body = lib.removeSuffix "\n" text;
    in
    if body == "" then
      "plugin ${name}"
    else
      ''
        plugin ${name} {
        ${indent body}
        }'';

  # `baseDir` is a parameter because the validation runs in the build
  # sandbox, where the data directory does not exist.
  mkConf =
    baseDir:
    pkgs.writeText "ncollectd.conf" ''
      base-dir "${baseDir}"
      plugin-dir "${package}/lib/ncollectd"
      auto-load-plugin true

      # stdout is the journal
      plugin log_file {
          log-level ${cfg.logLevel}
          file STDOUT
          format text "!all" message severity
      }

      ${lib.concatStringsSep "\n\n" (lib.mapAttrsToList pluginBlock cfg.plugins)}

      ${cfg.extraConfig}
    '';

  unvalidatedConf = mkConf cfg.dataDir;

  conf =
    if cfg.validateConfig then
      pkgs.runCommand "ncollectd.conf" { } ''
        echo "testing ${unvalidatedConf}"
        ${package}/bin/ncollectd -t -B -C ${mkConf "."}
        cp ${unvalidatedConf} $out
      ''
    else
      unvalidatedConf;
in
{
  options.services.ncollectd = {
    enable = lib.mkEnableOption "the ncollectd statistics collection daemon";

    package = lib.mkPackageOption pkgs "ncollectd" { };

    finalPackage = lib.mkOption {
      type = lib.types.package;
      readOnly = true;
      default = package;
      defaultText = lib.literalExpression "config.services.ncollectd.package";
      description = "The package that is used, after applying {option}`buildMinimalPackage`.";
    };

    buildMinimalPackage = lib.mkOption {
      type = lib.types.bool;
      default = false;
      description = ''
        Build a package that only contains the plugins named in
        {option}`plugins`, instead of using {option}`package` with all of
        them. Plugins that are only mentioned in {option}`extraConfig` are
        not included.
      '';
    };

    validateConfig = lib.mkOption {
      type = lib.types.bool;
      default = true;
      description = ''
        Check the syntax of the generated configuration at build time with
        `ncollectd -t`.
      '';
    };

    dataDir = lib.mkOption {
      type = lib.types.path;
      default = "/var/lib/ncollectd";
      description = "Data directory of the daemon (`base-dir`).";
    };

    logLevel = lib.mkOption {
      type = lib.types.enum [
        "debug"
        "info"
        "notice"
        "warning"
        "err"
      ];
      default = "info";
      description = "Log level of the messages sent to the journal.";
    };

    plugins = lib.mkOption {
      type = lib.types.attrsOf lib.types.lines;
      default = { };
      example = lib.literalExpression ''
        {
          cpu = "";
          memory = "";
          write_http = '''
            instance "example" {
                url "https://metrics.example.org/write"
            }
          ''';
        }
      '';
      description = ''
        Plugins to load and their configuration, in the syntax of
        {manpage}`ncollectd.conf(5)`. An empty string loads the plugin with
        its defaults.
      '';
    };

    extraConfig = lib.mkOption {
      type = lib.types.lines;
      default = "";
      description = "Text appended to the generated configuration file.";
    };

    capabilities = lib.mkOption {
      type = lib.types.nullOr (lib.types.listOf lib.types.str);
      default = null;
      example = [
        "CAP_NET_RAW"
        "CAP_SYS_RAWIO"
      ];
      description = ''
        The daemon runs as root. `null` leaves it with every capability;
        a list restricts it to those capabilities (`[ ]` drops all of
        them, which is enough for the plugins that only read `/proc`
        and `/sys` or talk to network services).

        Known requirements:

        | Plugin      | Capability                                 |
        |-------------|--------------------------------------------|
        | ceph        | `CAP_DAC_OVERRIDE`                         |
        | exec        | `CAP_SETUID` `CAP_SETGID`                  |
        | intel_rdt   | `CAP_SYS_RAWIO`                            |
        | iptables    | `CAP_NET_ADMIN`                            |
        | ping        | `CAP_NET_RAW`                              |
        | processes   | `CAP_NET_ADMIN` (delay accounting only)    |
        | smart       | `CAP_SYS_RAWIO`                            |
        | turbostat   | `CAP_SYS_RAWIO`                            |
      '';
    };
  };

  config = lib.mkIf cfg.enable {
    environment.systemPackages = [ package ];

    systemd.tmpfiles.rules = [
      "d '${cfg.dataDir}' 0755 root root - -"
    ];

    systemd.services.ncollectd = {
      description = "ncollectd statistics collection daemon";
      documentation = [
        "man:ncollectd(1)"
        "man:ncollectd.conf(5)"
      ];
      after = [
        "local-fs.target"
        "network.target"
      ];
      wantedBy = [ "multi-user.target" ];
      restartTriggers = [ conf ];

      serviceConfig = {
        # The daemon tells systemd when it is ready and stays in the
        # foreground when NOTIFY_SOCKET is set.
        Type = "notify";
        NotifyAccess = "main";
        ExecStart = "${package}/bin/ncollectd -f -C ${conf}";
        Restart = "on-failure";
        RestartSec = 3;
      }
      // lib.optionalAttrs (cfg.capabilities != null) {
        CapabilityBoundingSet = lib.concatStringsSep " " cfg.capabilities;
        NoNewPrivileges = true;
      };
    };
  };
}
