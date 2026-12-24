# Included by the core's modules/CMakeLists.txt after the `modules` target exists.
#
# The core links the MySQL client library privately into its `database` target,
# so its include directories do not reach module code. PlayerbotsDatabase.cpp
# needs the complete MySQLPreparedStatement type (which pulls in mysql.h) and
# Playerbots.cpp uses ER_BAD_DB_ERROR from mysqld_error.h. Linking the imported
# `mysql` target here propagates those include directories to the module build.
target_link_libraries(modules
  PRIVATE
    mysql)

# The planner's sources get a precompiled header of their own (src/PlannerPCH.h). CMake has one per target, so they are
# an object library beside `modules`, compiled with its options and handed on to whatever links it.
if (USE_SCRIPTPCH AND TARGET modules)
  file(GLOB_RECURSE PLANNER_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/src/Ai/World/Rpg/*.cpp)
  # Sources elsewhere that reach the planner's headers and took more than 5 s to compile without
  foreach(PLANNER_SOURCE
      Ai/Awareness/FightJudgement.cpp
      Ai/Awareness/WayDanger.cpp
      Ai/Base/Actions/AcceptInvitationAction.cpp
      Ai/Base/Actions/BuyAction.cpp
      Ai/Base/Actions/CheckMountStateAction.cpp
      Ai/Base/Actions/ChooseTargetActions.cpp
      Ai/Base/Actions/LootAction.cpp
      Ai/Base/Actions/ReleaseSpiritAction.cpp
      Ai/Base/Actions/SellAction.cpp
      Ai/Base/Table/SpecRowTrigger.cpp
      Ai/Base/Trigger/GenericTriggers.cpp
      Ai/Base/Value/CarrierTurnValue.cpp
      Ai/Base/Value/GrindTargetValue.cpp
      Ai/Base/Value/ItemUsageValue.cpp
      Ai/Base/Value/SideTaskValue.cpp
      Ai/Base/Value/StatsValues.cpp
      Ai/Item/GlyphReader.cpp
      Ai/Item/ItemDemand.cpp
      Ai/Item/ItemUsable.cpp
      Ai/Item/ItemUseCommands.cpp
      Ai/Item/UseBuffsStrategy.cpp
      Ai/World/Pvp/PvpPlace.cpp
      Bot/AssemblyMgr.cpp
      Bot/BotProfessionMgr.cpp
      Bot/BridgeAbilities.cpp
      Bot/BridgeBotState.cpp
      Bot/ConfigTables.cpp
      Bot/Debug/AwarenessWayCommands.cpp
      Bot/Debug/BotWatch.cpp
      Bot/Debug/WorldLogWriter.cpp
      Bot/Engine/BuildSharedActionContexts.cpp
      Bot/Engine/BuildSharedTriggerContexts.cpp
      Bot/Engine/BuildSharedValueContexts.cpp
      Bot/Engine/CombatTrace.cpp
      Bot/Factory/PlayerbotFactory.cpp
      Bot/GroupPurposeMgr.cpp
      Bot/GuildBankFacts.cpp
      Bot/GuildBook.cpp
      Bot/GuildOrderWish.cpp
      Bot/PlayerbotAI.cpp
      Bot/PlayerbotAIEngineRules.cpp
      Bot/PlayerbotAIScheduler.cpp
      Bot/QuestGroupBoard.cpp
      Bot/QuestGroupCommands.cpp
      Bot/QuestGroupConfig.cpp
      Bot/QuestGroupForming.cpp
      Bot/QuestGroupStop.cpp
      Bot/QuestShare.cpp
      Bot/RandomPlayerbotMgr.cpp
      Mgr/GatherNode/GatherNodeMgr.cpp
      Mgr/Item/LootObjectStack.cpp
      Mgr/Travel/TravelGraph.cpp
      Script/Commands/LabCommands.cpp
      Script/Commands/RouteCommands.cpp
      Script/PlayerbotCommandScript.cpp
      Script/Playerbots.cpp
  )
    if (EXISTS ${CMAKE_CURRENT_LIST_DIR}/src/${PLANNER_SOURCE})
      list(APPEND PLANNER_SOURCES ${CMAKE_CURRENT_LIST_DIR}/src/${PLANNER_SOURCE})
    endif()
  endforeach()

  get_target_property(MODULES_SOURCES modules SOURCES)
  list(REMOVE_ITEM MODULES_SOURCES ${PLANNER_SOURCES})
  set_target_properties(modules PROPERTIES SOURCES "${MODULES_SOURCES}")

  add_library(modules-planner OBJECT ${PLANNER_SOURCES})
  target_link_libraries(modules-planner PRIVATE $<TARGET_PROPERTY:modules,LINK_LIBRARIES>)
  target_include_directories(modules-planner PRIVATE $<TARGET_PROPERTY:modules,INCLUDE_DIRECTORIES>)
  target_compile_definitions(modules-planner PRIVATE $<TARGET_PROPERTY:modules,COMPILE_DEFINITIONS>)
  target_compile_options(modules-planner PRIVATE $<TARGET_PROPERTY:modules,COMPILE_OPTIONS>)
  target_precompile_headers(modules-planner PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/PlannerPCH.h)
  set_target_properties(modules-planner PROPERTIES FOLDER "modules")
  # Link items, not sources: the tools that take only the modules' compile flags ($<COMPILE_ONLY:modules>) get none
  target_link_libraries(modules INTERFACE $<TARGET_OBJECTS:modules-planner>)
endif()
