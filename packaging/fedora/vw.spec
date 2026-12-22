# Wraps the vw install staged by packaging/vw/build.sh; packaging/fedora/vw-package.sh
# defines vw_version, vw_stage, vw_files and vw_devel_files.
Name:           vw
Version:        %{vw_version}
Release:        1%{?dist}
Summary:        C++23 Wayland widget library with its own Vulkan renderer
License:        BSD-3-Clause
Packager:       %{packager}
URL:            https://github.com/binarylinuxx/vw

%global debug_package %{nil}

%description
vw draws bars, docks, launchers, lock screens and windows on Wayland with its
own Vulkan renderer. This package holds the shared library.

%package devel
Summary:        Development files for vw
Requires:       vw%{?_isa} = %{version}-%{release}
Requires:       json-devel
Recommends:     glslc

%description devel
Headers, the CMake package (find_package(vw)) and vw-shaderc, for building
programs on vw.

%install
mkdir -p %{buildroot}
cp -a %{vw_stage}/. %{buildroot}/

%files -f %{vw_files}

%files devel -f %{vw_devel_files}
