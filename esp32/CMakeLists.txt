# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

cmake_minimum_required(VERSION 3.16)
include("${CMAKE_CURRENT_LIST_DIR}/cmake/project.cmake")
project(muse-gadget)
include("${CMAKE_CURRENT_LIST_DIR}/cmake/validate_config.cmake")
if(CONFIG_MUSE_HU086_NES_LAUNCHER)
    add_custom_target(hu086_check_muse_size ALL
        COMMAND "${PYTHON}" -c "from pathlib import Path; import sys; size=Path(sys.argv[1]).stat().st_size; print('HU-086 signed Muse image:', size, 'bytes; slot limit with guard:', 0x3ef000); sys.exit(0 if 0 < size <= 0x3ef000 else 'HU-086 Muse exceeds the NES/Muse layout slot')" "${CMAKE_BINARY_DIR}/muse-gadget.bin"
        DEPENDS gen_project_binary VERBATIM)
    add_custom_target(hu086_refuse_flash
        COMMAND ${CMAKE_COMMAND} -E echo "HU-086 NES/Muse layout: generic flashing is disabled; exact-range deployment requires explicit approval."
        COMMAND ${CMAKE_COMMAND} -E false)
    foreach(target flash app-flash bootloader-flash partition-table-flash erase-flash)
        if(TARGET ${target})
            add_dependencies(${target} hu086_refuse_flash)
        endif()
    endforeach()
endif()
